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
#include "stack_monitor.h"

static const char *TAG = "link.autoupd";

#define NS          "autoupd"
#define KEY         "rec"
#define TICK_S      10
#define SAVE_S      600     // how often healthy time alone is written
#define TASK_STACK  4096

static au_record_t s_rec, s_saved;
static au_runtime_t s_rt;
static SemaphoreHandle_t s_lock;    // s_rec, which the ota task changes too
static const auto_update_ops_t *s_ops;
static bool s_rolling_back;         // what the download is; changed only between two

typedef enum {
    READY,
    STARTED,        // looking at a release or downloading it
    INSTALLED,      // the restart is all that's left
} stage_t;
static _Atomic stage_t s_stage = READY;

// Only on a task with an internal stack, as it writes flash.
static void save(bool now)
{
    au_record_t same_time = s_rec;
    same_time.healthy_s = s_saved.healthy_s;
    bool changed = memcmp(&same_time, &s_saved, sizeof(same_time)) != 0;
    // The first connection tells more than how long: this release can reach Muse.
    bool first = s_rec.healthy_s && !s_saved.healthy_s;
    if (!changed && !now && !first && s_rec.healthy_s - s_saved.healthy_s < SAVE_S) return;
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
    au_reset(&s_rec);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(s_rec);
        esp_err_t err = nvs_get_blob(h, KEY, &s_rec, &len);
        nvs_close(h);
        if (err != ESP_ERR_NVS_NOT_FOUND
            && (err != ESP_OK || len != sizeof(s_rec) || !au_valid(&s_rec))) {
            ESP_LOGW(TAG, "the saved record is no good (%s): starting over", esp_err_to_name(err));
            au_reset(&s_rec);
        }
    }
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
    // The rules here take over from the bootloader, which would go back to the
    // other slot, whatever it holds, at the next restart of any kind. It still
    // does that for an image that dies before this line, where nothing else can.
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK
        && state == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err != ESP_OK) ESP_LOGE(TAG, "could not keep this slot: %s", esp_err_to_name(err));
    }
}

static bool accept(const char *version, void *user)
{
    (void)user;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = au_accept(&s_rec, version);   // our task saves the try within a tick
    xSemaphoreGive(s_lock);
    return ok;
}

static void on_result(const ota_event_t *ev, void *user)
{
    (void)user;
    ESP_LOGI(TAG, "%s: %s", ev->new_version ? ev->new_version : "release", ev->detail);
    if (!s_rolling_back) {   // a rollback's tries were counted when they started
        xSemaphoreTake(s_lock, portMAX_DELAY);
        au_checked(&s_rec, ev->new_version != NULL);
        xSemaphoreGive(s_lock);
    }
    s_ops->busy(false);
    s_stage = ev->result == OTA_RESULT_APPLIED ? INSTALLED : READY;
}

static void check(void)
{
    static const ota_policy_t policy = { .accept = accept };
    ota_start_policy(CONFIG_HOMEHUB_OTA_RELEASE_URL, &policy, on_result, NULL);
}

static void roll_back(const char *stable, const uint8_t *sha)
{
    char url[192];
    snprintf(url, sizeof(url), "%s%s/gotchi2.bin", CONFIG_HOMEHUB_OTA_ROLLBACK_URL_PREFIX, stable);
    ESP_LOGW(TAG, "bad boot: going back to %s", stable);
    ota_policy_t policy = { .exact_version = stable, .exact_sha256 = sha };
    ota_start_policy(url, &policy, on_result, NULL);
}

static void task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(TICK_S * 1000));
        au_inputs_t in = { 0 };
        s_ops->inputs(&in);
        // Waiting for a good moment holds nothing up: the download is over, and
        // any other restart starts the new image too.
        stage_t stage = s_stage;
        bool restart = stage == INSTALLED && au_may_restart(&in, s_rolling_back);

        char stable[AU_VERSION_MAX + 1];
        uint8_t sha[AU_SHA_LEN];
        xSemaphoreTake(s_lock, portMAX_DELAY);
        au_action_t action = au_tick(&s_rec, &s_rt, &in, TICK_S);
        if (stage != READY) action = AU_NONE;
        if (action == AU_ROLLBACK) au_rollback_started(&s_rec, &s_rt);
        if (action != AU_NONE) s_rolling_back = action == AU_ROLLBACK;
        memcpy(stable, s_rec.stable, sizeof(stable));
        memcpy(sha, s_rec.stable_sha, sizeof(sha));
        save(restart);    // before a download that may end in a crash
        xSemaphoreGive(s_lock);

        if (restart) {
            ESP_LOGI(TAG, "restarting into the installed release");
            stack_monitor_record(NULL);
            esp_restart();
        }
        if (action == AU_NONE) continue;
        s_stage = STARTED;
        s_ops->busy(true);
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
