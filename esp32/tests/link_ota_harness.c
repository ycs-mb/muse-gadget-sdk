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

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "ota.h"
#include "esp_app_desc.h"

static esp_app_desc_t running = { .version = "999.0.0" };
static int callbacks;
static ota_result_t last_result;
static char last_detail[96];

const esp_app_desc_t *esp_app_get_description(void) { return &running; }

static void on_result(const ota_event_t *event, void *user) {
    assert(user == &callbacks);
    callbacks++;
    last_result = event->result;
    snprintf(last_detail, sizeof(last_detail), "%s", event->detail);
    if (event->running_version) {
        assert(strcmp(event->running_version, running.version) == 0);
    }
}

#if CONFIG_HOMEHUB_OTA_ENABLED
#include "esp_https_ota.h"
#include "esp_netif.h"
#include "lwip/dns.h"
#include "freertos/task.h"
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
#include "freertos/idf_additions.h"
#endif
#include "stack_monitor.h"

void *esp_crt_bundle_attach;
static esp_app_desc_t incoming = { .version = "1.0.1" };
static TaskFunction_t pending_task;
static void *pending_arg;
static int starts, downloads, finishes, aborts, reboots, installs;
static bool on_internal_stack;
static esp_err_t finish_result;
static int bad_connects, lookups;   // failed connections to come, and cache clears
static esp_err_t begin_error;
static bool on_tcpip_thread;

BaseType_t xTaskCreate(TaskFunction_t task, const char *name,
                       unsigned stack_depth, void *params,
                       unsigned priority, TaskHandle_t *out_handle) {
    (void)name; (void)stack_depth; (void)priority; (void)out_handle;
    assert(!pending_task);
    pending_task = task;
    pending_arg = params;
    return pdPASS;
}

#if CONFIG_SPIRAM_XIP_FROM_PSRAM
// The download task must ask for PSRAM, and only the install may use the
// internal stack: anything that maps flash asserts on another.
BaseType_t xTaskCreateWithCaps(TaskFunction_t task, const char *name,
                               unsigned stack_depth, void *params, unsigned priority,
                               TaskHandle_t *out_handle, unsigned caps) {
    assert(caps == MALLOC_CAP_SPIRAM);
    return xTaskCreate(task, name, stack_depth, params, priority, out_handle);
}
void vTaskDeleteWithCaps(TaskHandle_t task) { (void)task; }
static bool notified, suspended;
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return &pending_task; }
TaskHandle_t xTaskCreateStatic(TaskFunction_t task, const char *name,
                               unsigned stack_depth, void *params, unsigned priority,
                               StackType_t *stack, StaticTask_t *tcb) {
    (void)name; (void)priority;
    assert(stack && stack_depth >= 8192);
    installs++;
    notified = suspended = false;
    on_internal_stack = true;
    task(params);
    on_internal_stack = false;
    return tcb;
}
void xTaskNotifyGive(TaskHandle_t task) { assert(task == &pending_task); notified = true; }
void vTaskSuspend(TaskHandle_t task) { assert(!task && notified); suspended = true; }
unsigned ulTaskNotifyTake(int clear, TickType_t ticks) {
    (void)clear; (void)ticks;
    assert(notified);
    return 1;
}
eTaskState eTaskGetState(TaskHandle_t task) { assert(task); return suspended ? eSuspended : eRunning; }
#endif

void vTaskDelete(TaskHandle_t task) {
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
    assert(task && suspended);   // the install task, once it is off its stack
#endif
    (void)task;
}
void vTaskDelay(int ticks) { (void)ticks; }
void esp_restart(void) { reboots++; }
void stack_monitor_record(stack_monitor_t *state) { (void)state; }
const char *esp_err_to_name(esp_err_t err) { (void)err; return "fake error"; }

esp_err_t esp_https_ota_begin(const esp_https_ota_config_t *config,
                             esp_https_ota_handle_t *handle) {
    assert(!on_internal_stack);
    assert(strcmp(config->http_config->url, "https://example.com/update.bin") == 0);
    starts++;
    if (bad_connects) {
        bad_connects--;
        return begin_error;
    }
    *handle = &incoming;
    return ESP_OK;
}

esp_err_t esp_netif_tcpip_exec(esp_netif_callback_fn fn, void *ctx) {
    on_tcpip_thread = true;
    esp_err_t err = fn(ctx);
    on_tcpip_thread = false;
    return err;
}

void dns_clear_cache(void) {
    assert(on_tcpip_thread);
    lookups++;
}

esp_err_t esp_https_ota_get_img_desc(esp_https_ota_handle_t handle,
                                    esp_app_desc_t *desc) {
    assert(handle == &incoming);
    *desc = incoming;
    return ESP_OK;
}

esp_err_t esp_https_ota_perform(esp_https_ota_handle_t handle) {
    assert(handle == &incoming);
    assert(on_internal_stack == !!CONFIG_SPIRAM_XIP_FROM_PSRAM);
    downloads++;
    return ESP_OK;
}

bool esp_https_ota_is_complete_data_received(esp_https_ota_handle_t handle) {
    assert(handle == &incoming);
    return true;
}

esp_err_t esp_https_ota_finish(esp_https_ota_handle_t handle) {
    assert(handle == &incoming);
    assert(on_internal_stack == !!CONFIG_SPIRAM_XIP_FROM_PSRAM);
    finishes++;
    return finish_result;
}

esp_err_t esp_https_ota_abort(esp_https_ota_handle_t handle) {
    assert(handle == &incoming);
    aborts++;
    return ESP_OK;
}

static void attempt(const char *version, bool force, ota_result_t expected) {
    snprintf(incoming.version, sizeof(incoming.version), "%s", version);
    starts = downloads = finishes = aborts = reboots = installs = callbacks = 0;
    ota_start("https://example.com/update.bin", force, on_result, &callbacks);
    assert(callbacks == 0);
    assert(pending_task);
    TaskFunction_t task = pending_task;
    pending_task = NULL;
    task(pending_arg);
    assert(callbacks == 1);
    assert(last_result == expected);
    assert(starts == 1);
    assert(installs == (CONFIG_SPIRAM_XIP_FROM_PSRAM && expected != OTA_RESULT_SKIPPED));
    assert(downloads == (expected != OTA_RESULT_SKIPPED));
    assert(finishes == (expected != OTA_RESULT_SKIPPED));
    assert(aborts == (expected == OTA_RESULT_SKIPPED));
    assert(reboots == (expected == OTA_RESULT_APPLIED));
}

static int asked;
static bool accept_it(const char *version, void *user) {
    assert(user == &callbacks && ota_is_busy() && downloads == 0);
    asked++;
    return strcmp(version, "1000.0.0") == 0;
}

static void automatic_attempt(const char *version, int expected_asked, ota_result_t expected) {
    snprintf(incoming.version, sizeof(incoming.version), "%s", version);
    downloads = aborts = reboots = callbacks = asked = 0;
    ota_start_automatic("https://example.com/update.bin", accept_it, on_result, &callbacks);
    assert(ota_is_busy());
    ota_restart();      // would cut it off
    assert(reboots == 0);
    TaskFunction_t task = pending_task;
    pending_task = NULL;
    task(pending_arg);
    assert(callbacks == 1 && last_result == expected && asked == expected_asked);
    assert(downloads == (expected == OTA_RESULT_APPLIED));
    assert(reboots == 0 && !ota_is_busy());     // the caller picks the moment
}

static void automatic_tests(void) {
    snprintf(running.version, sizeof(running.version), "999.2.0");
    automatic_attempt("1000.0.0", 1, OTA_RESULT_APPLIED);
    automatic_attempt("1001.0.0", 1, OTA_RESULT_SKIPPED);
    // Older, or the same number in other words: never asked.
    static const char *const not_newer[] = { "999.1.0", "999.2.0", "999.2.0-1-gabc", "v999.2.0", "999.2" };
    for (size_t i = 0; i < sizeof(not_newer) / sizeof(not_newer[0]); i++) {
        automatic_attempt(not_newer[i], 0, OTA_RESULT_SKIPPED);
    }

    // Nor does the restart cut off one started from the phone or by the server.
    snprintf(incoming.version, sizeof(incoming.version), "1000.0.0");
    ota_start("https://example.com/update.bin", false, on_result, &callbacks);
    ota_restart();
    assert(ota_is_busy() && reboots == 0);
    finish_result = ESP_FAIL;
    TaskFunction_t task = pending_task;
    pending_task = NULL;
    task(pending_arg);
    assert(!ota_is_busy() && reboots == 0);
    ota_restart();
    assert(reboots == 1);
    // On the device it has restarted; until then no update can start.
    callbacks = 0;
    ota_start("https://example.com/update.bin", false, on_result, &callbacks);
    assert(!pending_task && callbacks == 1 && last_result == OTA_RESULT_FAILED);
}

// Each failed connection must be followed by a fresh lookup, up to a limit.
static void connect_attempt(esp_err_t error, int failures, int expected_starts,
                            ota_result_t expected) {
    begin_error = error;
    bad_connects = failures;
    starts = lookups = callbacks = reboots = 0;
    ota_start("https://example.com/update.bin", false, on_result, &callbacks);
    TaskFunction_t task = pending_task;
    pending_task = NULL;
    task(pending_arg);
    bad_connects = 0;
    assert(callbacks == 1 && last_result == expected);
    assert(starts == expected_starts && lookups == expected_starts - 1);
    assert(reboots == (expected == OTA_RESULT_APPLIED));
}
#endif

int main(void) {
#if CONFIG_HOMEHUB_OTA_ENABLED
    assert(ota_is_enabled());
    attempt("1.0.1", false, OTA_RESULT_SKIPPED);
    attempt("999.0.0", false, OTA_RESULT_SKIPPED);
    attempt("1000.0.0", false, OTA_RESULT_APPLIED);
    // force reinstalls the same version but never goes back to an older one.
    attempt("999.0.0", true, OTA_RESULT_APPLIED);
    attempt("1.0.1", true, OTA_RESULT_SKIPPED);
    assert(strcmp(last_detail, "image older than running version") == 0);
    attempt("no-version", true, OTA_RESULT_SKIPPED);
    snprintf(running.version, sizeof(running.version), "999.2.0");
    attempt("999.1.9", true, OTA_RESULT_SKIPPED);
    attempt("999.10.0", false, OTA_RESULT_APPLIED);
    attempt("v999.2.1", false, OTA_RESULT_APPLIED);
    attempt("999.2.0-1-gabc", false, OTA_RESULT_APPLIED);
    // A second request while one is waiting or running is turned away.
    snprintf(incoming.version, sizeof(incoming.version), "1.0.1");
    callbacks = 0;
    ota_start("https://example.com/update.bin", false, on_result, &callbacks);
    TaskFunction_t first = pending_task;
    pending_task = NULL;
    ota_start("https://example.com/update.bin", false, on_result, &callbacks);
    assert(!pending_task && callbacks == 1 && last_result == OTA_RESULT_FAILED);
    first(pending_arg);
    assert(callbacks == 2 && last_result == OTA_RESULT_SKIPPED);
    snprintf(incoming.version, sizeof(incoming.version), "1000.0.0");
    connect_attempt(ESP_ERR_HTTP_CONNECT, 3, 4, OTA_RESULT_APPLIED);
    connect_attempt(ESP_ERR_HTTP_CONNECT, 9, 4, OTA_RESULT_FAILED);
    connect_attempt(ESP_FAIL, 1, 1, OTA_RESULT_FAILED);   // not a connection problem
    finish_result = ESP_FAIL;
    attempt("1000.0.0", false, OTA_RESULT_FAILED);
    finish_result = ESP_OK;
    automatic_tests();
#else
    // No network, task or flash fakes are linked in this configuration.
    // A dependency on any of those operations would fail the link.
    assert(!ota_is_enabled());
    const char *urls[] = { "https://example.com/update.bin", "", NULL };
    for (unsigned i = 0; i < sizeof(urls) / sizeof(urls[0]); i++) {
        for (int force = 0; force <= 1; force++) {
            callbacks = 0;
            ota_start(urls[i], force, on_result, &callbacks);
            assert(callbacks == 1);
            assert(last_result == OTA_RESULT_SKIPPED);
            assert(strcmp(last_detail, "OTA disabled in this build") == 0);
            ota_start(urls[i], force, NULL, NULL);
        }
    }
#endif
    puts("OTA harness passed");
    return 0;
}
