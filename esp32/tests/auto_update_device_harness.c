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

static esp_app_desc_t s_app = { .version = "999.1.0", .app_elf_sha256 = { 1 } };
const esp_app_desc_t *esp_app_get_description(void) { return &s_app; }

// ---- Flash ----
static unsigned char s_blob[1024];
static size_t s_blob_len;
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)ns;
    *h = 1;
    return mode == NVS_READONLY && !s_blob_len ? ESP_ERR_NVS_NOT_FOUND : ESP_OK;
}
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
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
    assert(len <= sizeof(s_blob));
    memcpy(s_blob, value, len);
    s_blob_len = len;
    return ESP_OK;
}
const char *esp_err_to_name(esp_err_t err) { (void)err; return ""; }

// ---- App slots ----
static esp_partition_t s_slot;
static esp_ota_img_states_t s_state = ESP_OTA_IMG_VALID;
static esp_reset_reason_t s_reason = ESP_RST_POWERON;
static int s_kept;
const esp_partition_t *esp_ota_get_running_partition(void) { return &s_slot; }
const esp_partition_t *esp_ota_get_last_invalid_partition(void) { return NULL; }
esp_err_t esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *d)
{
    (void)p; (void)d;
    return ESP_FAIL;
}
esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *state)
{
    assert(p == &s_slot);
    *state = s_state;
    return ESP_OK;
}
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void)
{
    s_state = ESP_OTA_IMG_VALID;
    s_kept++;
    return ESP_OK;
}
esp_reset_reason_t esp_reset_reason(void) { return s_reason; }

// ---- Tasks ----
static bool s_locked;
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &s_locked; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t m, TickType_t t)
{
    (void)m; (void)t;
    assert(!s_locked);
    s_locked = true;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t m)
{
    (void)m;
    assert(s_locked);
    s_locked = false;
    return pdTRUE;
}
static TaskFunction_t s_task;
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack, void *arg,
                       unsigned prio, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)arg; (void)prio; (void)out;
    s_task = fn;
    return pdPASS;
}
void vTaskDelete(TaskHandle_t t) { (void)t; }
void stack_monitor_record(stack_monitor_t *m) { (void)m; }

static jmp_buf s_out;
static int s_ticks, s_restarts;
void vTaskDelay(int ms)
{
    assert(ms == TICK_S * 1000 && !s_locked);
    if (s_ticks-- == 0) longjmp(s_out, 1);
}
void esp_restart(void)
{
    s_restarts++;
    longjmp(s_out, 1);
}
static void run(int secs)
{
    s_ticks = secs / TICK_S;
    if (!setjmp(s_out)) s_task(NULL);
}

// ---- Downloads ----
static int s_starts;
static char s_url[192];
static ota_policy_t s_policy;
static char s_exact[33];
static uint8_t s_exact_sha[32];
static ota_status_cb s_done;
void ota_start_policy(const char *url, const ota_policy_t *policy, ota_status_cb cb, void *user)
{
    (void)user;
    assert(!s_locked);
    s_starts++;
    snprintf(s_url, sizeof(s_url), "%s", url);
    s_policy = *policy;
    if (policy->exact_version) {
        snprintf(s_exact, sizeof(s_exact), "%s", policy->exact_version);
        memcpy(s_exact_sha, policy->exact_sha256, 32);
    }
    s_done = cb;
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

static void restart(const char *version, uint8_t sha, esp_reset_reason_t reason)
{
    memset(&s_rec, 0xaa, sizeof(s_rec));
    memset(&s_saved, 0xaa, sizeof(s_saved));
    s_ops = NULL;
    s_stage = READY;
    s_rolling_back = false;
    snprintf(s_app.version, sizeof(s_app.version), "%s", version);
    s_app.app_elf_sha256[0] = sha;
    s_reason = reason;
    s_restarts = s_starts = 0;
    s_in = (au_inputs_t){ .wifi = true, .muse = true, .quiet = true, .idle = true, .battery_pct = 80 };
    auto_update_boot();
    auto_update_start(&OPS);
}

int main(void)
{
    // The bootloader must not go back to the other slot at the next restart.
    s_state = ESP_OTA_IMG_PENDING_VERIFY;
    restart("999.1.0", 1, ESP_RST_SW);
    assert(s_kept == 1 && s_blob_len == sizeof(au_record_t));
    restart("999.1.0", 1, ESP_RST_SW);
    assert(s_kept == 1);

    // What comes back from flash is not trusted.
    for (int len = 1; len <= (int)sizeof(au_record_t) + 8; len += 8) {
        memset(s_blob, 0xff, sizeof(s_blob));
        s_blob_len = len;
        restart("999.1.0", 1, ESP_RST_PANIC);
        assert(au_valid(&s_rec) && !s_rec.stable[0] && !s_rec.crashes);
        assert(strcmp(s_rec.current, "999.1.0") == 0);
    }

    // The first connection is saved at once: this release can reach Muse.
    run(10);
    restart("999.1.0", 1, ESP_RST_SW);
    assert(s_rec.healthy_s == 10);

    // A day connected, and it's stable. Now it looks for a newer one.
    run(AU_HEALTHY_S);
    restart("999.1.0", 1, ESP_RST_SW);
    assert(strcmp(s_rec.stable, "999.1.0") == 0);
    run(110);
    assert(!s_starts);
    run(10);
    assert(s_starts == 1 && s_busy && strcmp(s_url, CONFIG_HOMEHUB_OTA_RELEASE_URL) == 0);
    assert(!s_policy.exact_version);
    run(2 * AU_PERIOD_S);
    assert(s_starts == 1);   // one at a time

    // The try is in flash before the download ends, however it ends.
    assert(s_policy.accept("999.2.0", NULL));
    run(10);
    restart("999.1.0", 1, ESP_RST_PANIC);
    assert(s_rec.tries == 1);
    run(120);
    assert(s_policy.accept("999.2.0", NULL));
    finish(OTA_RESULT_FAILED, "999.2.0");
    assert(!s_busy);
    run(AU_PERIOD_S);
    assert(s_starts == 2 && s_policy.accept("999.2.0", NULL));
    finish(OTA_RESULT_FAILED, "999.2.0");
    run(AU_PERIOD_S);
    assert(s_starts == 3 && !s_policy.accept("999.2.0", NULL));
    finish(OTA_RESULT_SKIPPED, "999.2.0");

    // Reaching no release has a limit too.
    for (int i = 0; i < 3; i++) {
        run(AU_PERIOD_S);
        assert(s_starts == 4 + i);
        finish(OTA_RESULT_FAILED, NULL);
    }
    run(AU_UNREACHED_S - 10);
    assert(s_starts == 6);
    run(10);
    assert(s_starts == 7 && s_policy.accept("999.3.0", NULL));

    // Installed: restarts at a good moment, however long that takes, and
    // downloads nothing meanwhile.
    s_in.idle = s_in.quiet = false;
    finish(OTA_RESULT_APPLIED, "999.3.0");
    assert(!s_busy);
    run(5 * AU_PERIOD_S);
    s_in.quiet = true;
    run(100);
    s_in.idle = true; s_in.battery_pct = 30;
    run(100);
    assert(!s_restarts && s_starts == 7);
    s_in.battery_pct = 80;
    run(100);
    assert(s_restarts == 1);

    // It crashes twice: back to exactly the stable image, from its own release.
    s_state = ESP_OTA_IMG_PENDING_VERIFY;
    restart("999.3.0", 3, ESP_RST_SW);
    assert(s_kept == 2);
    restart("999.3.0", 3, ESP_RST_PANIC);
    restart("999.3.0", 3, ESP_RST_PANIC);
    s_in.idle = false;
    run(10);
    assert(s_starts == 1 && s_busy);
    assert(strcmp(s_url, CONFIG_HOMEHUB_OTA_ROLLBACK_URL_PREFIX "999.1.0/gotchi2.bin") == 0);
    assert(strcmp(s_exact, "999.1.0") == 0 && s_exact_sha[0] == 1 && !s_policy.accept);
    s_in.quiet = false;
    finish(OTA_RESULT_APPLIED, "999.1.0");
    run(100);
    assert(!s_restarts);
    s_in.quiet = true;
    run(10);
    assert(s_restarts == 1);
    restart("999.1.0", 1, ESP_RST_SW);
    assert(!s_rec.rollback && strcmp(s_rec.bad, "999.3.0") == 0);
    run(120);
    assert(s_starts == 1 && !s_policy.accept("999.3.0", NULL) && s_policy.accept("999.4.0", NULL));
    return 0;
}
