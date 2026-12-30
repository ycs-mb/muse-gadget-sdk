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

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "ota.h"

static const char *TAG = "link.autoupd";

#define NS          "autoupd"
#define KEY         "rec"
#define TICK_S      10
#define TASK_STACK  4096

typedef enum {
    READY,
    STARTED,        // looking at a release or downloading it
    INSTALLED,      // the restart is all that's left
} stage_t;
static _Atomic stage_t s_stage = READY;

// Our task's while READY, the ota task's while STARTED: never both at once.
static au_record_t s_rec;
static const auto_update_ops_t *s_ops;

// Also runs on the ota task. Its stack may be in PSRAM, but then so is the code,
// and NVS can be written from there (MUSE_FLASH_STACK_CAPS).
static bool save(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, KEY, &s_rec, sizeof(s_rec));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "could not save: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

static void load(void)
{
    au_reset(&s_rec);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_rec);
    esp_err_t err = nvs_get_blob(h, KEY, &s_rec, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(s_rec) || !au_valid(&s_rec)) {
        ESP_LOGW(TAG, "no usable record (%s): starting over", esp_err_to_name(err));
        au_reset(&s_rec);
    }
}

// The try is in flash before the download starts, or it doesn't start.
static bool accept(const char *version, void *user)
{
    (void)user;
    return au_accept(&s_rec, version) && save();
}

static void on_result(const ota_event_t *ev, void *user)
{
    (void)user;
    ESP_LOGI(TAG, "%s: %s", ev->new_version ? ev->new_version : "release", ev->detail);
    if (au_checked(&s_rec, ev->new_version != NULL)) save();
    s_ops->busy(false);
    s_stage = ev->result == OTA_RESULT_APPLIED ? INSTALLED : READY;   // last: hands s_rec back
}

static void task(void *arg)
{
    (void)arg;
    au_runtime_t rt = { 0 };
    load();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_S * 1000));
        stage_t stage = s_stage;
        if (stage == STARTED) {
            rt.uptime_s += TICK_S;
            continue;
        }
        au_inputs_t in = { 0 };
        s_ops->inputs(&in);
        if (stage == INSTALLED) {
            // Waiting holds nothing up: the download is over, and any other
            // restart starts the new release too.
            if (au_may_restart(&in)) ota_restart();
            continue;
        }
        if (!au_tick(&s_rec, &rt, &in, TICK_S)) continue;
        s_stage = STARTED;
        s_ops->busy(true);
        ota_start_automatic(CONFIG_HOMEHUB_OTA_RELEASE_URL, accept, on_result, NULL);
    }
}

void auto_update_start(const auto_update_ops_t *ops)
{
    if (s_ops) return;
    s_ops = ops;
    if (xTaskCreate(task, "autoupd", TASK_STACK, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "could not start");
    }
}

#endif
