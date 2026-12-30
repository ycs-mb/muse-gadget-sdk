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

#include "auto_update.h"

#include "sdkconfig.h"

#if CONFIG_HOMEHUB_OTA_AUTO
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "ota.h"

static const char *TAG = "link.autoupd";

#define NS          "autoupd"
#define KEY         "rec"
#define TICK_S      10
#define SAVE_S      600     // how often healthy time alone is written
#define TASK_STACK  4096

static au_record_t s_rec, s_saved;
static au_runtime_t s_rt;
static SemaphoreHandle_t s_lock;    // s_rec, which the ota task reads too
static const auto_update_ops_t *s_ops;
static bool s_rolling_back;
// A failed download, noted on the ota task and written by ours: flash can't be
// written from a stack in PSRAM.
static char s_failed[AU_VERSION_MAX + 1];
static atomic_bool s_has_failed;

static void save(bool now)
{
    au_record_t same_time = s_rec;
    same_time.healthy_s = s_saved.healthy_s;
    bool changed = memcmp(&same_time, &s_saved, sizeof(same_time)) != 0;
    if (!changed && !now && s_rec.healthy_s - s_saved.healthy_s < SAVE_S) return;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, KEY, &s_rec, sizeof(s_rec));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err == ESP_OK) {
        s_saved = s_rec;
    } else {
        ESP_LOGW(TAG, "could not save: %s", esp_err_to_name(err));
    }
}

static void load(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_rec);
    if (nvs_get_blob(h, KEY, &s_rec, &len) != ESP_OK || len != sizeof(s_rec)) {
        memset(&s_rec, 0, sizeof(s_rec));
    }
    nvs_close(h);
    s_saved = s_rec;
}

static bool crashed(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return true;
    default:
        return false;   // power, the reset button, a restart we asked for
    }
}

void auto_update_boot(void)
{
    load();
    const esp_app_desc_t *app = esp_app_get_description();
    char running[AU_VERSION_MAX + 1], reverted[AU_VERSION_MAX + 1];
    snprintf(running, sizeof(running), "%.*s", (int)sizeof(app->version), app->version);
    esp_app_desc_t bad;
    const esp_partition_t *invalid = esp_ota_get_last_invalid_partition();
    bool have_bad = invalid && esp_ota_get_partition_description(invalid, &bad) == ESP_OK;
    if (have_bad) snprintf(reverted, sizeof(reverted), "%.*s", (int)sizeof(bad.version), bad.version);
    au_boot(&s_rec, &s_rt, running, app->app_elf_sha256, crashed(), have_bad ? reverted : NULL);
    ESP_LOGI(TAG, "stable %s, running %s healthy %us, crashes %u%s",
             s_rec.stable[0] ? s_rec.stable : "none yet", running, (unsigned)s_rec.healthy_s,
             s_rec.crashes, s_rec.rollback ? ", rolling back" : "");
    save(true);
}

static bool accept(const char *version, void *user)
{
    (void)user;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = au_accept(&s_rec, version);
    xSemaphoreGive(s_lock);
    if (ok) s_ops->status(AUTO_UPDATE_DOWNLOADING);
    return ok;
}

static bool may_restart(void *user)
{
    (void)user;
    au_inputs_t in = { 0 };
    s_ops->inputs(&in);
    return in.quiet;
}

static void on_result(const ota_event_t *ev, void *user)
{
    (void)user;
    ESP_LOGI(TAG, "%s: %s", ev->new_version ? ev->new_version : "release", ev->detail);
    if (ev->result == OTA_RESULT_APPLIED) {
        s_ops->status(AUTO_UPDATE_INSTALLED);
    } else if (ev->result == OTA_RESULT_FAILED) {
        // Without a version nothing was downloaded: not one of the three tries.
        if (ev->new_version && !atomic_load(&s_has_failed)) {
            snprintf(s_failed, sizeof(s_failed), "%s", ev->new_version);
            atomic_store(&s_has_failed, true);
        }
        s_ops->status(AUTO_UPDATE_FAILED);
    }
}

static void check(void)
{
    static const ota_policy_t policy = { .accept = accept, .may_restart = may_restart };
    ota_start_policy(CONFIG_HOMEHUB_OTA_RELEASE_URL, &policy, on_result, NULL);
}

static void roll_back(const char *stable, const uint8_t *sha)
{
    char url[192];
    snprintf(url, sizeof(url), "%s%s/gotchi2.bin", CONFIG_HOMEHUB_OTA_ROLLBACK_URL_PREFIX, stable);
    ESP_LOGW(TAG, "bad boot: going back to %s", stable);
    ota_policy_t policy = {
        .exact_version = stable,
        .exact_sha256 = sha,
        .may_restart = may_restart,
    };
    s_ops->status(AUTO_UPDATE_DOWNLOADING);
    ota_start_policy(url, &policy, on_result, NULL);
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_S * 1000));
        au_inputs_t in = { 0 };
        s_ops->inputs(&in);

        char stable[AU_VERSION_MAX + 1];
        uint8_t sha[AU_SHA_LEN];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (atomic_load(&s_has_failed)) {
            // A rollback's tries were counted when they started.
            if (!s_rolling_back) au_failed(&s_rec, s_failed);
            atomic_store(&s_has_failed, false);
        }
        au_action_t action = au_tick(&s_rec, &s_rt, &in, TICK_S);
        if (action == AU_ROLLBACK) au_rollback_started(&s_rec, &s_rt);
        if (action != AU_NONE) s_rolling_back = action == AU_ROLLBACK;
        memcpy(stable, s_rec.stable, sizeof(stable));
        memcpy(sha, s_rec.stable_sha, sizeof(sha));
        save(false);    // before a download that may end in a restart
        xSemaphoreGive(s_lock);

        if (action == AU_CHECK) check();
        if (action == AU_ROLLBACK) roll_back(stable, sha);
    }
}

void auto_update_start(const auto_update_ops_t *ops)
{
    if (s_ops) return;
    s_lock = xSemaphoreCreateMutex();
    s_ops = ops;
    // An internal stack: this task writes flash.
    if (!s_lock || xTaskCreate(task, "autoupd", TASK_STACK, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "could not start");
    }
}

#else

void auto_update_boot(void)
{
}

void auto_update_start(const auto_update_ops_t *ops)
{
    (void)ops;
}

#endif
