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

// SPIKE ONLY (CGOTCHI-24A R1 and R5), not for merge and not for a release.
//
// Measures whether Bluetooth can start while the Gotchi runs, after Muse
// sessions, and whether Wi-Fi and Muse come back. tools/spike24a/gotchi_spike.py
// drives it over USB with ">spike..." lines; each answer is one "@spike {...}"
// line. Nothing here sends a note to a phone: no protocol v3 frame exists yet.
//
//   >spike?                          version, uptime and why it last restarted
//   >spike.mem                       memory now
//   >spike.win=MODE,HOLD,PRESS,AWAY  one window. MODE 0 stops Wi-Fi, 1 also frees its
//                                    driver, +2 starts Bluetooth even without a big
//                                    enough block. HOLD ms of advertising. PRESS starts a
//                                    recording as stage 0..3 begins (-1: none), stopped
//                                    unsaved afterwards. AWAY ms without a network first.
//   >spike.safe                      what a restart would lose now, if anything
//   >spike.relay=HOLD,CRASH          relay boot, if safe. CRASH 1: abort in the middle of it
//   >spike.rec                       starts a locked recording, or ends and keeps it
//   >spike.drop                      ends it unsaved
//   >spike.mode=ask|note|back        what a press does; "back" as it was before the spike
//   >spike.squeeze=BYTES             takes internal memory until no block is bigger; 0 gives it back
//   >spike.end                       removes the spike's own settings

#include "ble_spike.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "app.h"
#include "ble_server.h"
#include "config_store.h"
#include "identity.h"
#include "noise_control.h"
#include "spike_safe.h"
#include "wifi_mgr.h"

#include "muse_input.h"
#include "muse_link.h"
#include "muse_notes.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_voice.h"
#include "muse_wifi.h"

static const char *TAG = "link.spike";

#define NS "spike24a"
#define MODE_DEINIT 1
#define MODE_FORCE 2
// What app.c says the controller needs in one piece.
#define NEED_BLOCK (30 * 1024)
#define STACK 8192

void muse_hatch_spike_close(void);
bool muse_hatch_spike_up(void);

typedef struct {
    int mode, hold_ms, press, away_ms;
} window_t;

static atomic_bool s_busy, s_parking;
static SemaphoreHandle_t s_parked, s_release;
static window_t s_window;
static int s_n;
static bool s_relay, s_relay_crash;
static int s_relay_hold;
static int64_t s_press_us;
static void *s_ballast[64];
static int s_ballast_n;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

// ---- Memory ------------------------------------------------------------------

static void low_restart(void) {
    heap_caps_monitor_local_minimum_free_size_stop();
    heap_caps_monitor_local_minimum_free_size_start();
}

// i, ib: internal free and largest block. d, db: DMA-capable. il, dl: lowest since the last stage.
static void stage(const char *at, int64_t since_ms) {
    printf("@spike {\"ev\":\"s\",\"n\":%d,\"at\":\"%s\",\"ms\":%d,\"i\":%u,\"ib\":%u,\"d\":%u,\"db\":%u,"
           "\"il\":%u,\"dl\":%u,\"p\":%u}\n",
           s_n, at, (int)(now_ms() - since_ms),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_DMA),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    fflush(stdout);
    low_restart();
}

// ---- Restarting without losing anything --------------------------------------

static const char *unsafe_now(void) {
    muse_mode_t mode = muse_state_mode(NULL);
    spike_state_t s = {
        .recording = muse_notes_unsaved(),
        .saving = muse_notes_saving(),
        .held_audio = muse_voice_holds_audio(),
        .in_turn = mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING || mode == MUSE_MODE_SPEAKING,
        .updating = muse_link_updating(),
        .unconfirmed = app_update_unconfirmed(),
        .setup = !config_setup_complete() || muse_settings_ble_on(),
    };
    return spike_unsafe(&s);
}

static bool flag_set(const char *key, int32_t v) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_i32(h, key, v) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

static bool flag_get(const char *key, int32_t *v) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = nvs_get_i32(h, key, v) == ESP_OK;
    nvs_close(h);
    return ok;
}

static bool flag_erase(const char *key) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = key ? nvs_erase_key(h, key) : nvs_erase_all(h);
    bool ok = (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

// Returns only if something would be lost, and says what. A press between the
// first look and the restart is why it looks twice: from muse_voice_block() on
// no recording starts, and the voice task has had time to begin one it had
// already taken.
static const char *restart_if_safe(int32_t relay) {
    const char *why = unsafe_now();
    if (why) return why;
    muse_voice_block(true);
    vTaskDelay(pdMS_TO_TICKS(100));
    why = unsafe_now();
    if (!why && relay && !flag_set("relay", relay)) why = "flag";
    if (why) {
        muse_voice_block(false);
        return why;
    }
    printf("@spike {\"ev\":\"restart\",\"relay\":%d}\n", relay != 0);
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));   // for the line to get out
    esp_restart();
}

// ---- A press in the middle of a window ----------------------------------------

static void press_cb(void *arg) {
    (void)arg;
    s_press_us = esp_timer_get_time();
    muse_input_touch_lock();
}

// A little into the stage, so the press lands while it is under way.
static void press_if(int stage_no) {
    if (s_window.press != stage_no) return;
    static esp_timer_handle_t t;
    if (!t) {
        esp_timer_create_args_t a = { .callback = press_cb, .name = "spike" };
        if (esp_timer_create(&a, &t) != ESP_OK) return;
    }
    s_press_us = 0;
    esp_timer_start_once(t, 30 * 1000);
}

static bool pressed(void) {
    return muse_state_mode(NULL) == MUSE_MODE_LISTENING;
}

// ---- Bluetooth ----------------------------------------------------------------

static void stuck_cb(void *arg) {
    printf("@spike {\"ev\":\"stuck\",\"n\":%d,\"in\":\"%s\"}\n", s_n, (const char *)arg);
    fflush(stdout);
}

static esp_timer_handle_t guard(const char *what) {
    esp_timer_handle_t t = NULL;
    esp_timer_create_args_t a = { .callback = stuck_cb, .arg = (void *)what, .name = "spikeg" };
    if (esp_timer_create(&a, &t) == ESP_OK) esp_timer_start_once(t, 10 * 1000 * 1000);
    return t;
}

static void unguard(esp_timer_handle_t t) {
    if (!t) return;
    esp_timer_stop(t);
    esp_timer_delete(t);
}

static esp_err_t bt_start(bool *advertising) {
    esp_timer_handle_t g = guard("ble_start");
    ble_server_set_spike(true);
    esp_err_t err = ble_server_start(identity_ble_name(), NULL);
    *advertising = false;
    for (int i = 0; err == ESP_OK && i < 300 && !(*advertising = ble_server_is_advertising()); i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    unguard(g);
    return err;
}

static esp_err_t bt_stop(void) {
    esp_timer_handle_t g = guard("ble_stop");
    esp_err_t err = ble_server_stop();
    ble_server_set_spike(false);
    unguard(g);
    return err;
}

// ---- One window -----------------------------------------------------------------

static bool wait_for(bool (*done)(void), int ms) {
    for (int64_t end = now_ms() + ms; now_ms() < end; vTaskDelay(pdMS_TO_TICKS(20))) {
        if (done()) return true;
    }
    return done();
}

static bool muse_down(void) { return !muse_hatch_spike_up(); }
static bool idle(void) { return muse_state_mode(NULL) == MUSE_MODE_IDLE; }
static bool parked(void) { return uxSemaphoreGetCount(s_parked) > 0; }

static void window_task(void *arg) {
    (void)arg;
    window_t w = s_window;
    const char *failed = NULL;
    esp_err_t start = ESP_ERR_INVALID_STATE, stop = ESP_ERR_INVALID_STATE, off = ESP_FAIL, on = ESP_FAIL;
    bool advertising = false, refused = false, joined = false, link = false, muse = false, cut = false;
    int64_t t_all = now_ms(), t = t_all, t_cut = 0;
    int join_ms = -1, link_ms = -1, muse_ms = -1, cut_ms = -1;
    s_n++;
    low_restart();
    stage("before", t);

    atomic_store(&s_parking, true);
    if (!wait_for(parked, 45000)) {
        atomic_store(&s_parking, false);
        // It may have parked just now.
        if (xSemaphoreTake(s_parked, pdMS_TO_TICKS(1500)) == pdTRUE) xSemaphoreGive(s_release);
        failed = "keeper";
        goto done;
    }
    xSemaphoreTake(s_parked, 0);

    // Muse's own session first, then Link's with its tunnel, then the network.
    t = now_ms();
    press_if(0);
    muse_hatch_spike_close();
    wait_for(muse_down, 3000);
    while (!app_wifi_nap()) {
        if (now_ms() - t > 20000) {
            failed = "gate";
            goto unpark;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    stage("closed", t);

    t = now_ms();
    press_if(1);
    off = wifi_mgr_radio_off(w.mode & MODE_DEINIT);
    stage("wifi_off", t);
    if (off == ESP_ERR_TIMEOUT) {
        failed = "wifi_off";
        goto join;
    }
    // Never Bluetooth beside a radio that may still be on.
    cut = pressed();
    if (off == ESP_OK && !cut) {
        refused = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < NEED_BLOCK && !(w.mode & MODE_FORCE);
        if (!refused) {
            t = now_ms();
            press_if(2);
            start = bt_start(&advertising);
            stage("ble_on", t);
            if (start == ESP_OK) {
                t = now_ms();
                press_if(3);
                while (now_ms() - t < w.hold_ms && !(cut = pressed())) vTaskDelay(pdMS_TO_TICKS(5));
                cut = cut || pressed();
                if (cut) t_cut = now_ms();
                stage("ble_held", t);
                t = now_ms();
                stop = bt_stop();
                stage("ble_off", t);
            }
        }
    } else if (cut) {
        t_cut = now_ms();
    }
    t = now_ms();
    if (start != ESP_OK || stop == ESP_OK) {
        on = wifi_mgr_radio_on(w.mode & MODE_DEINIT);
        stage("wifi_on", t);
    } else {
        failed = "ble_stop";   // it may still have the radio: leave Wi-Fi off
    }
    if (t_cut) cut_ms = (int)(now_ms() - t_cut);

    if (w.press >= 0) {
        // Recording goes on for a second with the radio back, then is dropped.
        vTaskDelay(pdMS_TO_TICKS(1000));
        int64_t began;
        size_t lost;
        muse_notes_last_start(&began, &lost);
        bool rec = pressed();
        muse_input_touch_cancel();
        wait_for(idle, 3000);
        printf("@spike {\"ev\":\"press\",\"n\":%d,\"stage\":%d,\"recorded\":%s,\"ms\":%d,\"lost\":%u}\n", s_n,
               w.press, rec ? "true" : "false",
               began >= s_press_us && s_press_us ? (int)((began - s_press_us) / 1000) : -1, (unsigned)lost);
        fflush(stdout);
    }
    if (failed) goto unpark;
    if (on != ESP_OK) {
        failed = "wifi_on";
        goto unpark;
    }
    if (w.away_ms) {
        vTaskDelay(pdMS_TO_TICKS(w.away_ms));
        stage("away", t);
    }

join:
    t = now_ms();
    for (int i = 0; i < 3 && !joined; i++) {
        joined = app_wifi_join_saved(20000, false) == APP_WIFI_JOINED;
        if (!joined) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    join_ms = (int)(now_ms() - t);
    stage("joined", t);
    for (t = now_ms(); joined && now_ms() - t < 60000 && !(link && muse); vTaskDelay(pdMS_TO_TICKS(20))) {
        if (!link && (link = noise_ctrl_is_connected())) {
            link_ms = (int)(now_ms() - t);
            stage("link", t);
        }
        if (!muse && (muse = muse_hatch_spike_up())) {
            muse_ms = (int)(now_ms() - t);
            stage("muse", t);
        }
    }
    vTaskDelay(pdMS_TO_TICKS(3000));
    stage("after", t_all);

unpark:
    atomic_store(&s_parking, false);
    xSemaphoreGive(s_release);
done:
    printf("@spike {\"ev\":\"win\",\"n\":%d,\"mode\":%d,\"failed\":%s%s%s,\"off\":%d,\"refused\":%s,\"start\":%d,"
           "\"adv\":%s,\"cut\":%s,\"cut_ms\":%d,\"stop\":%d,\"on\":%d,\"joined\":%s,\"join_ms\":%d,\"link\":%s,"
           "\"link_ms\":%d,\"muse\":%s,\"muse_ms\":%d,\"heap_ok\":%s,\"stack\":%u,\"ms\":%d}\n",
           s_n, w.mode, failed ? "\"" : "", failed ? failed : "null", failed ? "\"" : "", off,
           refused ? "true" : "false", start, advertising ? "true" : "false", cut ? "true" : "false", cut_ms, stop,
           on, joined ? "true" : "false", join_ms, link ? "true" : "false", link_ms, muse ? "true" : "false",
           muse_ms, heap_caps_check_integrity(MALLOC_CAP_INTERNAL, true) ? "true" : "false",
           (unsigned)(STACK - uxTaskGetStackHighWaterMark(NULL)), (int)(now_ms() - t_all));
    fflush(stdout);
    atomic_store(&s_busy, false);
    vTaskDeleteWithCaps(NULL);
}

bool ble_spike_keeper_park(void) {
    if (!atomic_load(&s_parking)) return false;
    xSemaphoreGive(s_parked);
    xSemaphoreTake(s_release, portMAX_DELAY);
    return true;
}

// ---- Relay boot -----------------------------------------------------------------

bool ble_spike_relay_boot(void) { return s_relay; }

// In app_run, in place of joining Wi-Fi. The keeper waits for that to be over,
// so nothing else uses the radio.
void ble_spike_relay_run(void) {
    bool advertising = false;
    int64_t t = now_ms();
    s_n = 0;
    low_restart();
    stage("relay_boot", 0);
    esp_err_t stop = ESP_FAIL, off = wifi_mgr_radio_off(false), start = ESP_FAIL;
    stage("relay_wifi_off", t);
    if (off == ESP_OK) {
        t = now_ms();
        start = bt_start(&advertising);
        stage("relay_ble_on", t);
    }
    if (s_relay_crash) abort();   // the flag is gone already, so the next start is a normal one
    bool cut = false;
    for (t = now_ms(); start == ESP_OK && now_ms() - t < s_relay_hold && !(cut = pressed());) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (start == ESP_OK) stop = bt_stop();
    printf("@spike {\"ev\":\"relay\",\"off\":%d,\"start\":%d,\"adv\":%s,\"cut\":%s,\"stop\":%d,\"up_ms\":%d}\n", off,
           start, advertising ? "true" : "false", cut ? "true" : "false", stop, (int)now_ms());
    fflush(stdout);
    // Back to a normal start, once nothing would be lost.
    const char *last = "";
    for (;;) {
        const char *why = restart_if_safe(0);
        if (strcmp(why, last) != 0) {
            printf("@spike {\"ev\":\"relay_wait\",\"why\":\"%s\"}\n", why);
            fflush(stdout);
            last = why;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

// ---- Commands -------------------------------------------------------------------

static void relay_task(void *arg) {
    int32_t relay = (int32_t)(intptr_t)arg;
    const char *why = restart_if_safe(relay);
    printf("@spike {\"ev\":\"kept\",\"why\":\"%s\"}\n", why);
    fflush(stdout);
    atomic_store(&s_busy, false);
    vTaskDeleteWithCaps(NULL);
}

static bool run(TaskFunction_t task, void *arg) {
    if (atomic_exchange(&s_busy, true)) {
        printf("@spike {\"ev\":\"busy\"}\n");
        return false;
    }
    if (xTaskCreateWithCaps(task, "spike", STACK, arg, 4, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
        atomic_store(&s_busy, false);
        printf("@spike {\"ev\":\"error\",\"why\":\"no task\"}\n");
        return false;
    }
    return true;
}

static void squeeze(size_t target) {
    while (s_ballast_n && !target) heap_caps_free(s_ballast[--s_ballast_n]);
    while (target && s_ballast_n < (int)(sizeof(s_ballast) / sizeof(s_ballast[0]))) {
        size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        if (big <= target) break;
        // Half of the block each time, so that what's left is in pieces, as after long use.
        void *p = heap_caps_malloc(big / 2 > target ? target : big / 2, MALLOC_CAP_INTERNAL);
        if (!p) break;
        s_ballast[s_ballast_n++] = p;
    }
}

static void mode(const char *name) {
    int32_t was;
    if (!flag_get("was", &was)) {
        was = muse_settings_dictaphone();
        flag_set("was", was);
    }
    muse_settings_set_dictaphone(!strcmp(name, "back") ? was != 0 : !strcmp(name, "note"));
    if (!strcmp(name, "back")) flag_erase("was");
}

static bool command(const char *line) {
    if (!strcmp(line, "?")) {
        printf("@spike {\"ev\":\"hello\",\"ver\":\"%s\",\"up_ms\":%d,\"reset\":%d,\"relay\":%s,\"n\":%d,\"busy\":%s,"
               "\"note_mode\":%s}\n",
               esp_app_get_description()->version, (int)now_ms(), (int)esp_reset_reason(),
               s_relay ? "true" : "false", s_n, atomic_load(&s_busy) ? "true" : "false",
               muse_settings_dictaphone() ? "true" : "false");
    } else if (!strcmp(line, ".mem")) {
        stage("mem", now_ms());
    } else if (!strncmp(line, ".win=", 5)) {
        window_t w = { .press = -1 };
        if (sscanf(line + 5, "%d,%d,%d,%d", &w.mode, &w.hold_ms, &w.press, &w.away_ms) != 4 || w.hold_ms < 0
            || w.hold_ms > 60000 || w.away_ms < 0 || w.away_ms > 60000) {
            return false;
        }
        if (!atomic_load(&s_busy)) {
            s_window = w;
            run(window_task, NULL);
        } else {
            printf("@spike {\"ev\":\"busy\"}\n");
        }
    } else if (!strcmp(line, ".safe")) {
        const char *why = unsafe_now();
        printf("@spike {\"ev\":\"safe\",\"safe\":%s,\"why\":\"%s\"}\n", why ? "false" : "true", why ? why : "");
    } else if (!strncmp(line, ".relay=", 7)) {
        int hold, crash;
        if (sscanf(line + 7, "%d,%d", &hold, &crash) != 2 || hold < 1 || hold > 60000) return false;
        run(relay_task, (void *)(intptr_t)(crash ? -hold : hold));
    } else if (!strcmp(line, ".rec")) {
        muse_input_touch_lock();
    } else if (!strcmp(line, ".drop")) {
        muse_input_touch_cancel();
    } else if (!strcmp(line, ".mode=ask") || !strcmp(line, ".mode=note") || !strcmp(line, ".mode=back")) {
        mode(line + 6);
    } else if (!strncmp(line, ".squeeze=", 9)) {
        squeeze((size_t)strtoul(line + 9, NULL, 10));
        stage("squeezed", now_ms());
    } else if (!strcmp(line, ".end")) {
        printf("@spike {\"ev\":\"end\",\"ok\":%s}\n", flag_erase(NULL) ? "true" : "false");
    } else {
        return false;
    }
    fflush(stdout);
    return true;
}

void ble_spike_init(void) {
    s_parked = xSemaphoreCreateBinary();
    s_release = xSemaphoreCreateBinary();
    int32_t relay;
    if (flag_get("relay", &relay)) {
        // Before anything of the relay boot runs: whatever happens in it, the
        // next start is a normal one. If the flag won't go, this one is too.
        if (flag_erase("relay")) {
            s_relay = true;
            s_relay_crash = relay < 0;
            s_relay_hold = relay < 0 ? -relay : relay;
        } else {
            ESP_LOGE(TAG, "the relay flag won't go; starting as usual");
        }
    }
    muse_input_spike_commands(command);
    ESP_LOGW(TAG, "SPIKE FIRMWARE, not a release%s", s_relay ? ": relay boot" : "");
}
