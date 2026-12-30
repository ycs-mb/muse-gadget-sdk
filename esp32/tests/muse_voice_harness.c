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

/* Runs muse_voice.c's own loop on scripted touch events, for
 * test_muse_voice_cancel.py. Each argument is EVENT@CHUNK: what the input task
 * posts once that many 20 ms chunks have been read. Prints what reached Hatch. */
#include <setjmp.h>

#include "../components/muse/muse_voice.c"

#define RUN_CHUNKS 2000   /* 40 s */

static struct { muse_ptt_t type; int at; } s_script[8];
static int s_events_n, s_chunk_n, s_begun, s_ended, s_cancelled, s_answered;
static jmp_buf s_over;

esp_err_t muse_audio_read(int16_t *mono, size_t frames)
{
    memset(mono, 0, frames * sizeof(*mono));
    s_chunk_n++;
    for (int i = 0; i < s_events_n; i++) {
        if (s_script[i].at == s_chunk_n) {
            muse_input_event_t ev = { .type = s_script[i].type };
            xQueueSend(s_queue, &ev, 0);
        }
    }
    if (s_chunk_n == RUN_CHUNKS) {
        longjmp(s_over, 1);
    }
    return ESP_OK;
}

void muse_hatch_turn_begin(void) { s_begun++; }
void muse_hatch_turn_end(void) { s_ended++; }
void muse_hatch_turn_cancel(void) { s_cancelled++; }
size_t muse_hatch_turn_audio_wait(const int16_t *p, size_t n, int ms) { (void)p; (void)ms; return n; }
muse_hatch_ev_t muse_hatch_turn_event(char *text, size_t cap)
{
    (void)cap;
    text[0] = '\0';
    if (s_answered == s_ended) {
        return MUSE_HATCH_EV_NONE;
    }
    s_answered = s_ended;
    return MUSE_HATCH_EV_DONE;
}
void muse_hatch_status(muse_hatch_status_t *out) { *out = (muse_hatch_status_t){ .state = MUSE_HATCH_REACHABLE }; }
bool muse_hatch_ready(void) { return true; }
bool muse_wifi_connected(void) { return true; }

/* Not part of what's tested. */
void muse_hatch_turn_audio(const int16_t *p, size_t n) { (void)p; (void)n; }
size_t muse_hatch_turn_read(int16_t *p, size_t n, int ms) { (void)p; (void)n; (void)ms; return 0; }
bool muse_hatch_turn_caption(size_t n, char *out, size_t cap) { (void)n; (void)out; (void)cap; return false; }
size_t muse_hatch_mp3_selftest(int16_t **pcm) { (void)pcm; return 0; }
void muse_hatch_set_resting(bool on) { (void)on; }
void muse_wifi_apply(void) { }
void muse_wifi_power(muse_wifi_power_t p) { (void)p; }
esp_err_t muse_audio_init(int v, int g) { (void)v; (void)g; return ESP_OK; }
esp_err_t muse_audio_write(const int16_t *p, size_t n) { (void)p; (void)n; return ESP_OK; }
float muse_audio_dbfs(const int16_t *p, size_t n) { (void)p; (void)n; return -60; }
float muse_audio_level(const int16_t *p, size_t n) { (void)p; (void)n; return 0; }
void muse_audio_power(bool on) { (void)on; }
void muse_audio_selftest(void) { }
void muse_audio_loopback_test(int v) { (void)v; }
void muse_audio_chirp(int rising) { (void)rising; }
int muse_settings_volume(void) { return 0; }
int muse_settings_mic_gain(void) { return 0; }
void muse_text_to_ascii(char *s, size_t cap) { (void)s; (void)cap; }

int main(int argc, char **argv)
{
    static const char *const names[] = {
        [MUSE_PTT_DOWN] = "down", [MUSE_PTT_UP] = "up", [MUSE_LOCK_TOGGLE] = "lock", [MUSE_LOCK_CANCEL] = "cancel",
    };
    for (int i = 1; i < argc; i++) {
        char *at = strchr(argv[i], '@');
        *at = '\0';
        for (size_t t = 0; t < sizeof(names) / sizeof(names[0]); t++) {
            if (!strcmp(argv[i], names[t])) {
                s_script[s_events_n].type = (muse_ptt_t)t;
                s_script[s_events_n++].at = atoi(at + 1);
            }
        }
    }
    esp_log_level_set("*", ESP_LOG_NONE);
    muse_state_init();
    if (muse_voice_start(xQueueCreate(16, sizeof(muse_input_event_t))) != ESP_OK) {
        return 1;
    }
    if (!setjmp(s_over)) {
        voice_task(NULL);
    }
    printf("begun=%d sent=%d cancelled=%d locked=%d kept=%d idle=%d\n", s_begun, s_ended, s_cancelled,
           muse_state_recording_locked(), s_held_count + (s_rec != NULL), muse_state_mode(NULL) == MUSE_MODE_IDLE);
    return 0;
}
