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

// The device side of automatic updates: main/auto_update.c with its flash,
// download and clock faked. Included, not linked, so that a restart can clear
// its memory.

#include "auto_update.c"

#include <assert.h>
#include <setjmp.h>
#include <string.h>

// ---- Flash ----
static unsigned char s_blob[256];
static size_t s_blob_len;
static unsigned char s_written[256];    // not in flash until committed
static size_t s_written_len;
static esp_err_t s_open_err, s_set_err, s_commit_err;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)ns;
    *h = 1;
    if (mode == NVS_READONLY) return s_blob_len ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
    return s_open_err;
}
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    if (s_commit_err != ESP_OK) return s_commit_err;
    memcpy(s_blob, s_written, s_written_len);
    s_blob_len = s_written_len;
    return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    (void)h; (void)key;
    if (*len < s_blob_len) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(out, s_blob, s_blob_len);
    *len = s_blob_len;
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *value, size_t len)
{
    (void)h; (void)key;
    if (s_set_err != ESP_OK) return s_set_err;
    assert(len <= sizeof(s_written));
    memcpy(s_written, value, len);
    s_written_len = len;
    return ESP_OK;
}
const char *esp_err_to_name(esp_err_t err) { (void)err; return ""; }

// ---- Tasks ----
static TaskFunction_t s_task;
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack, void *arg,
                       unsigned prio, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)arg; (void)prio; (void)out;
    s_task = fn;
    return pdPASS;
}

// Runs the task from its start, with a new clock, for a while. s_rec is read
// from flash again; s_stage stays.
static jmp_buf s_out;
static int s_ticks;
void vTaskDelay(int ms)
{
    assert(ms == TICK_S * 1000);
    if (s_ticks-- == 0) longjmp(s_out, 1);
}
static void run(int secs)
{
    s_ticks = secs / TICK_S;
    if (!setjmp(s_out)) s_task(NULL);
}

// ---- Downloads ----
static int s_starts, s_restarts;
static bool (*s_accept)(const char *version, void *user);
static ota_status_cb s_done;
void ota_start_automatic(const char *url, bool (*accept_cb)(const char *version, void *user),
                         ota_status_cb cb, void *user)
{
    (void)user;
    assert(strcmp(url, CONFIG_HOMEHUB_OTA_RELEASE_URL) == 0);
    s_starts++;
    s_accept = accept_cb;
    s_done = cb;
}
void ota_restart(void)
{
    s_restarts++;   // comes back, as if another update was running
}
static void finish(ota_result_t result, const char *version)
{
    ota_event_t ev = { .result = result, .detail = "", .new_version = version };
    s_done(&ev, NULL);
}

// ---- The Gotchi ----
static au_inputs_t s_in;
static bool s_busy;
static void inputs(au_inputs_t *out) { *out = s_in; }
static void busy(bool on) { s_busy = on; }
static const auto_update_ops_t OPS = { .inputs = inputs, .busy = busy };

// A restart, and then the check that comes AU_SETTLE_S after it.
static void restart_and_check(void)
{
    memset(&s_rec, 0xaa, sizeof(s_rec));
    s_ops = NULL;
    s_stage = READY;
    s_starts = s_restarts = 0;
    s_in = (au_inputs_t){ .muse = true, .idle = true, .battery_pct = 80 };
    auto_update_start(&OPS);
    run(AU_SETTLE_S - TICK_S);
    assert(!s_starts);
    run(AU_SETTLE_S);
    assert(s_starts == 1 && s_busy);
}

int main(void)
{
    // What comes back from flash is not trusted.
    for (int len = 0; len <= (int)sizeof(au_record_t) + 4; len += 4) {
        memset(s_blob, 0xff, sizeof(s_blob));
        s_blob_len = len;
        restart_and_check();
        assert(au_valid(&s_rec) && !s_rec.tries && !s_rec.unreached);
    }
    s_blob_len = 0;

    // Each try is in flash before the download: a crash right after it counts.
    for (int i = 1; i <= AU_MAX_TRIES; i++) {
        restart_and_check();
        assert(s_accept("999.2.0", NULL));
        assert(((au_record_t *)s_blob)->tries == (uint32_t)i);
    }
    restart_and_check();
    assert(!s_accept("999.2.0", NULL) && !s_accept("999.1.9", NULL));
    finish(OTA_RESULT_SKIPPED, "999.2.0");
    assert(!s_busy && s_stage == READY);

    // If the try can't be saved, there is no download.
    esp_err_t *const errs[] = { &s_open_err, &s_set_err, &s_commit_err };
    for (int i = 0; i < 3; i++) {
        restart_and_check();
        *errs[i] = ESP_FAIL;
        assert(!s_accept("999.3.0", NULL));
        *errs[i] = ESP_OK;
    }
    restart_and_check();
    assert(s_accept("999.3.0", NULL) && s_rec.tries == 1);

    // One at a time, and back to normal after a failure.
    run(2 * AU_PERIOD_S);
    assert(s_starts == 1);
    finish(OTA_RESULT_FAILED, "999.3.0");
    assert(!s_busy && s_stage == READY && s_rec.unreached == 0);

    // Reaching no release is remembered over a restart.
    for (uint32_t i = 1; i <= AU_MAX_TRIES; i++) {
        restart_and_check();
        finish(OTA_RESULT_FAILED, NULL);
        assert(((au_record_t *)s_blob)->unreached == i);
    }

    // Installed: restarts at a good moment, however long that takes, keeps
    // trying if it can't, and downloads nothing meanwhile.
    restart_and_check();
    assert(s_accept("999.3.0", NULL));
    s_in.idle = false;
    finish(OTA_RESULT_APPLIED, "999.3.0");
    assert(!s_busy);
    run(2 * AU_PERIOD_S);
    s_in.idle = true;
    s_in.battery_pct = 30;
    run(100);
    assert(!s_restarts && s_starts == 1);
    s_in.battery_pct = 80;
    s_in.muse = false;
    run(2 * TICK_S);
    assert(s_restarts == 2 && s_starts == 1);
    return 0;
}
