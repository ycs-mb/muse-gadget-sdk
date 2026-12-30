/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "ota.h"
#include "esp_app_desc.h"
#include "sdkconfig.h"

#include <stddef.h>

bool ota_is_enabled(void) {
#if CONFIG_HOMEHUB_OTA_ENABLED
    return true;
#else
    return false;
#endif
}

#if CONFIG_HOMEHUB_OTA_ENABLED
#include "stack_monitor.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_https_ota.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
#include "freertos/idf_additions.h"
#endif
#include "lwip/dns.h"

static const char *TAG = "link.ota";

#define OTA_HTTP_TIMEOUT_MS        30000
#define OTA_MAX_REDIRECTS          5
#define OTA_HTTP_TX_BUFFER_BYTES   4096
#define OTA_USER_AGENT_BYTES       64
#define OTA_CONNECT_TRIES          4

// The TLS handshake needs a big stack, and with the UI, Wi-Fi and the control
// session up no 16 KB block of internal RAM is left. Where code and rodata run
// from PSRAM, that stack can be there too. Mapping flash still needs an internal
// stack (ESP-IDF asserts it), which writing an app slot does at both ends
// (otadata, then the image check), so the install gets a small one of its own,
// held from boot.
#define OTA_TASK_STACK             16384
#define OTA_INSTALL_STACK          8192

typedef struct {
    char *url;
    bool force;
    ota_status_cb cb;
    void *user;
    bool automatic;     // from ota_start_policy()
    bool exact;
    char exact_version[sizeof(((esp_app_desc_t *)0)->version) + 1];
    uint8_t exact_sha256[32];
    bool (*accept)(const char *version, void *user);
} ota_ctx_t;

// Parse a leading "[v]MAJOR.MINOR.PATCH" into three components. Non-numeric
// suffixes (e.g. git-describe "-15-gabc-dirty") are ignored.
static void parse_ver(const char *s, long out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (!s) return;
    if (*s == 'v' || *s == 'V') s++;
    for (int i = 0; i < 3 && *s; i++) {
        char *end;
        out[i] = strtol(s, &end, 10);
        if (end == s) break;
        s = end;
        if (*s == '.') s++; else break;
    }
}

// Compares the numeric components only: negative if `cand` is older than `cur`,
// 0 if equal, positive if newer. A version without numbers counts as 0.0.0.
static int version_compare(const char *cand, const char *cur) {
    long a[3], b[3];
    parse_ver(cand, a);
    parse_ver(cur, b);
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    }
    return 0;
}

// True if `cand` is a newer version than `cur`. Numeric semver components win;
// if they're equal, any string difference (e.g. differing git-describe builds)
// counts as newer, and an identical string counts as not-newer.
static bool version_is_newer(const char *cand, const char *cur) {
    int order = version_compare(cand, cur);
    if (order != 0) return order > 0;
    if (cand && cur && strcmp(cand, cur) != 0) return true;
    return false;
}

// One update at a time: a second would write the same app slot.
static atomic_flag s_busy = ATOMIC_FLAG_INIT;

static void emit(ota_ctx_t *ctx, ota_result_t result, const char *detail,
                 const char *new_version, const char *running_version) {
    if (!ctx->cb) return;
    ota_event_t ev = {
        .result = result,
        .detail = detail,
        .new_version = new_version,
        .running_version = running_version,
    };
    ctx->cb(&ev, ctx->user);
}

static esp_err_t ota_http_event_handler(esp_http_client_event_t *evt) {
    const char *phase = evt->user_data ? (const char *)evt->user_data : "ota";
    switch (evt->event_id) {
        case HTTP_EVENT_HEADERS_SENT:
            ESP_LOGI(TAG, "%s request headers sent", phase);
            break;
        case HTTP_EVENT_ON_HEADER:
#if CONFIG_HOMEHUB_DEV_BUILD
            ESP_LOGI(TAG, "%s response header: %s", phase,
                     evt->header_key ? evt->header_key : "<unknown>");
#endif
            break;
        case HTTP_EVENT_REDIRECT: {
            esp_http_client_redirect_event_data_t *redirect =
                (esp_http_client_redirect_event_data_t *)evt->data;
            ESP_LOGI(TAG, "%s redirect status=%d", phase,
                     redirect ? redirect->status_code : 0);
            break;
        }
        case HTTP_EVENT_ERROR:
            ESP_LOGW(TAG, "%s http event error", phase);
            break;
        default:
            break;
    }
    return ESP_OK;
}

#if CONFIG_HOMEHUB_DEV_BUILD
static void log_request_headers(const char *phase, const char *method,
                                const char *url, const char *user_agent) {
    (void)url;
    ESP_LOGI(TAG, "%s request: %s", phase, method);
    ESP_LOGI(TAG, "%s request header: User-Agent: %s",
             phase, user_agent ? user_agent : "");
    ESP_LOGI(TAG, "%s request header: Accept: <unset>", phase);
    ESP_LOGI(TAG, "%s request header: Range: <unset>", phase);
}
#else
static void log_request_headers(const char *phase, const char *method,
                                const char *url, const char *user_agent) {
    (void)phase;
    (void)method;
    (void)url;
    (void)user_agent;
}
#endif

// Downloads the rest of the image, checks it and makes it the next to boot. Ends
// the handle either way; on failure `msg` says what went wrong.
static esp_err_t install(esp_https_ota_handle_t handle, char *msg, size_t msg_len) {
    esp_err_t err;
    while ((err = esp_https_ota_perform(handle)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        // streaming; yield briefly between reads
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (err != ESP_OK) {
        snprintf(msg, msg_len, "download failed: %s", esp_err_to_name(err));
        esp_https_ota_abort(handle);
        return err;
    }
    if (!esp_https_ota_is_complete_data_received(handle)) {
        snprintf(msg, msg_len, "incomplete image received");
        esp_https_ota_abort(handle);
        return ESP_FAIL;
    }
    // finish() validates SHA-256 + signature (when enabled) and sets the boot
    // partition. Do NOT abort after calling finish.
    err = esp_https_ota_finish(handle);
    if (err != ESP_OK) {
        snprintf(msg, msg_len, "verify/finish failed: %s", esp_err_to_name(err));
    }
    return err;
}

#if CONFIG_SPIRAM_XIP_FROM_PSRAM
typedef struct {
    esp_https_ota_handle_t handle;
    char *msg;
    size_t msg_len;
    esp_err_t err;
    TaskHandle_t waiter;
} install_args_t;

static void install_task(void *arg) {
    install_args_t *a = (install_args_t *)arg;
    a->err = install(a->handle, a->msg, a->msg_len);
    stack_monitor_record(NULL);
    xTaskNotifyGive(a->waiter);
    vTaskSuspend(NULL);   // run_install() deletes it
}

static esp_err_t run_install(esp_https_ota_handle_t handle, char *msg, size_t msg_len) {
    // Internal RAM: only EXT_RAM_BSS_ATTR data goes to PSRAM. s_busy keeps this
    // to one install at a time.
    static StackType_t s_stack[OTA_INSTALL_STACK];
    static StaticTask_t s_tcb;
    install_args_t args = {
        .handle = handle, .msg = msg, .msg_len = msg_len,
        .err = ESP_FAIL, .waiter = xTaskGetCurrentTaskHandle(),
    };
    TaskHandle_t task = xTaskCreateStatic(install_task, "ota_install", OTA_INSTALL_STACK,
                                          &args, 5, s_stack, &s_tcb);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // Off its stack before that is used again.
    while (eTaskGetState(task) != eSuspended) vTaskDelay(1);
    vTaskDelete(task);
    return args.err;
}
#else
#define run_install install
#endif

static esp_err_t clear_dns_cache(void *arg) {
    (void)arg;
    dns_clear_cache();
    return ESP_OK;
}

// lwIP keeps one address per host until its TTL ends, so a server that doesn't
// answer would fail every attempt for up to an hour. Look the hosts up again,
// which normally gives another of their addresses.
static esp_err_t begin(const esp_https_ota_config_t *cfg, esp_https_ota_handle_t *handle) {
    esp_err_t err;
    for (int tries = 1; ; tries++) {
        err = esp_https_ota_begin(cfg, handle);
        if (err != ESP_ERR_HTTP_CONNECT || tries == OTA_CONNECT_TRIES) return err;
        ESP_LOGW(TAG, "could not connect (try %d of %d)", tries, OTA_CONNECT_TRIES);
        esp_netif_tcpip_exec(clear_dns_cache, NULL);   // the cache belongs to that thread
    }
}

// Streaming OTA on a dedicated task (callers are often on the WS event-handler
// or BLE-host thread, which must not block). Reads the incoming descriptor,
// applies the version gate, then downloads/verifies/installs and reboots.
static void ota_task(void *arg) {
    ota_ctx_t *ctx = (ota_ctx_t *)arg;
    char running[sizeof(esp_app_get_description()->version) + 1];
    memcpy(running, esp_app_get_description()->version, sizeof(running) - 1);
    running[sizeof(running) - 1] = '\0';
    char user_agent[OTA_USER_AGENT_BYTES];
    snprintf(user_agent, sizeof(user_agent), "HatchLink/%s", running);
    ESP_LOGI(TAG, "begin OTA (force=%d, running=%s)", ctx->force, running);

    const char *ota_url = ctx->url;
    log_request_headers("ota download", "GET", ota_url, user_agent);

    esp_http_client_config_t http_cfg = {
        .url = ota_url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = user_agent,
        .timeout_ms = OTA_HTTP_TIMEOUT_MS,
        .keep_alive_enable = true,
        .max_redirection_count = OTA_MAX_REDIRECTS,
        .buffer_size_tx = OTA_HTTP_TX_BUFFER_BYTES,
        .event_handler = ota_http_event_handler,
        .user_data = (void *)"ota download",
    };
    esp_https_ota_config_t ota_cfg = {
        .http_config = &http_cfg,
    };

    esp_https_ota_handle_t handle = NULL;
    esp_err_t err = begin(&ota_cfg, &handle);
    if (err != ESP_OK || !handle) {
        char msg[96];
        snprintf(msg, sizeof(msg), "begin failed: %s", esp_err_to_name(err));
        ESP_LOGE(TAG, "%s", msg);
        emit(ctx, OTA_RESULT_FAILED, msg, NULL, running);
        goto done;
    }

    esp_app_desc_t new_desc;
    err = esp_https_ota_get_img_desc(handle, &new_desc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not read image descriptor: %s",
                 esp_err_to_name(err));
        esp_https_ota_abort(handle);
        emit(ctx, OTA_RESULT_FAILED, "could not read image descriptor", NULL, running);
        goto done;
    }
    char new_version[sizeof(new_desc.version) + 1];
    memcpy(new_version, new_desc.version, sizeof(new_desc.version));
    new_version[sizeof(new_desc.version)] = '\0';
    ESP_LOGI(TAG, "incoming version=%s", new_version);

    // An old release still carries a valid signature, so `force` must not bring
    // back a flaw that a later one fixed. It only allows a reinstall. The one way
    // back is the exact release that already ran well here.
    if (ctx->exact) {
        if (strcmp(new_version, ctx->exact_version) != 0
            || memcmp(new_desc.app_elf_sha256, ctx->exact_sha256, sizeof(ctx->exact_sha256)) != 0) {
            ESP_LOGW(TAG, "refusing %s: not the release asked for", new_version);
            esp_https_ota_abort(handle);
            emit(ctx, OTA_RESULT_FAILED, "not the release asked for", new_version, running);
            goto done;
        }
    } else if (version_compare(new_version, running) < 0) {
        ESP_LOGW(TAG, "refusing downgrade: %s older than %s", new_version, running);
        esp_https_ota_abort(handle);
        emit(ctx, OTA_RESULT_SKIPPED, "image older than running version",
             new_version, running);
        goto done;
    }
    // Nobody is there to judge a suffix, which says nothing about which is newer.
    bool newer = ctx->automatic ? version_compare(new_version, running) > 0
                                : version_is_newer(new_version, running);
    if (!ctx->exact && !ctx->force && !newer) {
        ESP_LOGW(TAG, "skipping: %s not newer than %s", new_version, running);
        esp_https_ota_abort(handle);
        emit(ctx, OTA_RESULT_SKIPPED, "image not newer than running version",
             new_version, running);
        goto done;
    }

    if (ctx->accept && !ctx->accept(new_version, ctx->user)) {
        ESP_LOGW(TAG, "skipping %s: not to be installed by itself", new_version);
        esp_https_ota_abort(handle);
        emit(ctx, OTA_RESULT_SKIPPED, "version held back", new_version, running);
        goto done;
    }

    char msg[96];
    err = run_install(handle, msg, sizeof(msg));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "%s", msg);
        emit(ctx, OTA_RESULT_FAILED, msg, new_version, running);
        goto done;
    }

    ESP_LOGI(TAG, "applied %s -> %s%s", running, new_version, ctx->automatic ? "" : ", rebooting");
    emit(ctx, OTA_RESULT_APPLIED, "applied", new_version, running);
    if (ctx->automatic) goto done;
    // Let any status notification flush before the reboot tears down the link.
    vTaskDelay(pdMS_TO_TICKS(750));
    stack_monitor_record(NULL);
    esp_restart();

done:
    free(ctx->url);
    free(ctx);
    atomic_flag_clear(&s_busy);
    stack_monitor_record(NULL);
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
    vTaskDeleteWithCaps(NULL);
#else
    vTaskDelete(NULL);
#endif
}

static void start(const char *url, bool force, const ota_policy_t *policy,
                  ota_status_cb cb, void *user) {
    ota_ctx_t *ctx = url && *url ? calloc(1, sizeof(*ctx)) : NULL;
    if (ctx) {
        ctx->url = strdup(url);
        ctx->force = force;
        ctx->cb = cb;
        ctx->user = user;
        if (policy) {
            ctx->automatic = true;
            ctx->accept = policy->accept;
            ctx->exact = policy->exact_version && policy->exact_sha256;
            if (ctx->exact) {
                snprintf(ctx->exact_version, sizeof(ctx->exact_version), "%s", policy->exact_version);
                memcpy(ctx->exact_sha256, policy->exact_sha256, sizeof(ctx->exact_sha256));
            }
        }
    }
    if (!ctx || !ctx->url) {
        ESP_LOGE(TAG, "could not start OTA: %s",
                 url && *url ? "out of memory" : "empty URL");
        if (ctx) free(ctx);
        if (cb) {
            ota_event_t ev = { .result = OTA_RESULT_FAILED,
                               .detail = url && *url ? "out of memory" : "empty url" };
            cb(&ev, user);
        }
        return;
    }
    if (atomic_flag_test_and_set(&s_busy)) {
        ESP_LOGW(TAG, "an update is already running");
        free(ctx->url);
        free(ctx);
        if (cb) {
            ota_event_t ev = { .result = OTA_RESULT_FAILED,
                               .detail = "an update is already running" };
            cb(&ev, user);
        }
        return;
    }
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
    BaseType_t created = xTaskCreateWithCaps(ota_task, "ota", OTA_TASK_STACK, ctx, 5, NULL,
                                             MALLOC_CAP_SPIRAM);
#else
    BaseType_t created = xTaskCreate(ota_task, "ota", OTA_TASK_STACK, ctx, 5, NULL);
#endif
    if (created != pdPASS) {
        ESP_LOGE(TAG, "could not start OTA task");
        atomic_flag_clear(&s_busy);
        free(ctx->url);
        free(ctx);
        if (cb) {
            ota_event_t ev = { .result = OTA_RESULT_FAILED,
                               .detail = "could not start ota task" };
            cb(&ev, user);
        }
    }
}

void ota_start(const char *url, bool force, ota_status_cb cb, void *user) {
    start(url, force, NULL, cb, user);
}

void ota_start_policy(const char *url, const ota_policy_t *policy, ota_status_cb cb, void *user) {
    start(url, false, policy, cb, user);
}

#else

void ota_start_policy(const char *url, const ota_policy_t *policy, ota_status_cb cb, void *user) {
    (void)policy;
    ota_start(url, false, cb, user);
}

void ota_start(const char *url, bool force, ota_status_cb cb, void *user) {
    (void)url;
    (void)force;
    if (cb) {
        ota_event_t ev = {
            .result = OTA_RESULT_SKIPPED,
            .detail = "OTA disabled in this build",
            .new_version = NULL,
            .running_version = esp_app_get_description()->version,
        };
        cb(&ev, user);
    }
}

#endif
