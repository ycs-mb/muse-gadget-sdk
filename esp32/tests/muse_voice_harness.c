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
 * test_muse_voice_cancel.py and test_muse_voice_resend.py. An EVENT@CHUNK
 * argument is what the input task posts once that many 20 ms chunks have gone by
 * ("sleep" puts Muse to sleep instead); any other argument is how Hatch takes the
 * next note (outcome_t), and the ones after those are answered. Prints what
 * reached Hatch. Built with CONFIG_MUSE_DICTAPHONE, "dictate" is that mode, and
 * it prints what became of the notes instead. */
#include <setjmp.h>

/* Time goes by in chunks, as fast as the loop runs. */
#include "esp_timer.h"
#include "freertos/task.h"
static int64_t script_time_us(void);
static void script_delay(int ms);
#define esp_timer_get_time script_time_us
#undef vTaskDelay
#define vTaskDelay(ticks) script_delay((int)(ticks))

#include "../components/muse/muse_voice.c"

#if CONFIG_MUSE_DICTAPHONE
#define RUN_CHUNKS 18000  /* 6 minutes */
#else
#define RUN_CHUNKS 6000   /* 2 minutes */
#endif
#define CHUNK_MS 20

typedef enum {
    ANSWERED,   /* taken, with a reply */
    LOST,       /* all of it went up, then the turn failed before Hatch said it has the note */
    QUIET,      /* all of it went up, and nothing more is heard */
    FAILED,     /* the turn failed with the note not all up, or refused */
    STUCK,      /* still going up, however long */
} outcome_t;
static const char *const OUTCOMES[] = { "answered", "lost", "quiet", "failed", "stuck" };

static struct { muse_ptt_t type; int at; } s_script[8];
static outcome_t s_outcomes[16], s_outcome;
static int s_events_n, s_chunk_n, s_begun, s_ended, s_cancelled, s_answered, s_sleep_at, s_deaf_at;
static bool s_up;
static jmp_buf s_over;

static int64_t script_time_us(void)
{
    return (int64_t)s_chunk_n * CHUNK_MS * 1000;
}

static void script_tick(void)
{
    s_chunk_n++;
    if (s_chunk_n == s_sleep_at) {
        muse_state_set_asleep(true);
    }
    for (int i = 0; i < s_events_n; i++) {
        if (s_script[i].at == s_chunk_n) {
            muse_input_event_t ev = { .type = s_script[i].type };
            xQueueSend(s_queue, &ev, 0);
        }
    }
    if (s_chunk_n == RUN_CHUNKS) {
        longjmp(s_over, 1);
    }
}

static void script_delay(int ms)
{
    for (; ms > 0; ms -= CHUNK_MS) {
        script_tick();
    }
}

esp_err_t muse_audio_read(int16_t *mono, size_t frames)
{
    memset(mono, 0, frames * sizeof(*mono));
    script_tick();
    return s_chunk_n == s_deaf_at ? ESP_FAIL : ESP_OK;
}

void muse_hatch_turn_begin(void) { s_begun++; s_up = false; }
void muse_hatch_turn_end(void)
{
    s_outcome = s_outcomes[s_ended++];
    s_up = s_outcome == ANSWERED || s_outcome == LOST || s_outcome == QUIET;
}
bool muse_hatch_turn_uploaded(void) { return s_up; }
void muse_hatch_turn_cancel(void) { s_cancelled++; }
size_t muse_hatch_turn_audio_wait(const int16_t *p, size_t n, int ms) { (void)p; (void)ms; return n; }
muse_hatch_ev_t muse_hatch_turn_event(char *text, size_t cap)
{
    (void)cap;
    text[0] = '\0';
    if (s_answered == s_ended || s_outcome == QUIET || s_outcome == STUCK) {
        return MUSE_HATCH_EV_NONE;
    }
    s_answered = s_ended;
    return s_outcome == ANSWERED ? MUSE_HATCH_EV_DONE : MUSE_HATCH_EV_ERROR;
}
void muse_hatch_status(muse_hatch_status_t *out) { *out = (muse_hatch_status_t){ .state = MUSE_HATCH_REACHABLE }; }
bool muse_hatch_ready(void) { return true; }
bool muse_wifi_connected(void) { return true; }

/* Not part of what's tested. */
void muse_hatch_turn_audio(const int16_t *p, size_t n) { (void)p; (void)n; }
size_t muse_hatch_turn_read(int16_t *p, size_t n, int ms) { (void)p; (void)n; script_delay(ms); return 0; }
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

#if CONFIG_MUSE_DICTAPHONE
static bool s_dictaphone, s_storage = true, s_recording;
static size_t s_note_frames;
static int s_kept, s_dropped;
static char s_caption[MUSE_CAPTION_MAX];

bool muse_settings_dictaphone(void) { return s_dictaphone; }
bool muse_notes_sending(void) { return false; }
bool muse_notes_begin(void)
{
    s_note_frames = 0;
    return s_recording = s_storage;
}
void muse_notes_audio(const int16_t *pcm, size_t frames)
{
    (void)pcm;
    s_note_frames += s_recording ? frames : 0;
    uint32_t v = UINT32_MAX;
    muse_state_caption(s_caption, sizeof(s_caption), &v);   /* the last one while recording */
}
muse_notes_saved_t muse_notes_end(bool keep, bool whole)
{
    s_recording = false;
    *(keep ? &s_kept : &s_dropped) += 1;
    return whole ? MUSE_NOTE_SAVED : MUSE_NOTE_SAVED_PART;
}
#endif

int main(int argc, char **argv)
{
    static const char *const names[] = {
        [MUSE_PTT_DOWN] = "down", [MUSE_PTT_UP] = "up", [MUSE_LOCK_TOGGLE] = "lock", [MUSE_LOCK_CANCEL] = "cancel",
    };
    int outcomes_n = 0;
    for (int i = 1; i < argc; i++) {
        char *at = strchr(argv[i], '@');
        if (!at) {
#if CONFIG_MUSE_DICTAPHONE
            s_dictaphone |= !strcmp(argv[i], "dictate");
            s_storage &= strcmp(argv[i], "nowhere") != 0;
#endif
            for (size_t o = 0; o < sizeof(OUTCOMES) / sizeof(OUTCOMES[0]); o++) {
                if (!strcmp(argv[i], OUTCOMES[o])) {
                    s_outcomes[outcomes_n++] = (outcome_t)o;
                }
            }
            continue;
        }
        *at = '\0';
        if (!strcmp(argv[i], "sleep")) {
            s_sleep_at = atoi(at + 1);
        }
        if (!strcmp(argv[i], "deaf")) {
            s_deaf_at = atoi(at + 1);
        }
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
#if CONFIG_MUSE_DICTAPHONE
    if (s_dictaphone) {
        char now[MUSE_CAPTION_MAX];
        uint32_t v = UINT32_MAX;
        muse_state_caption(now, sizeof(now), &v);
        printf("kept=%d dropped=%d ms=%zu hatch=%d locked=%d idle=%d [%s] [%s]\n", s_kept, s_dropped,
               s_note_frames / 16, s_begun, muse_state_recording_locked(), muse_state_mode(NULL) == MUSE_MODE_IDLE,
               s_caption, now);
        return 0;
    }
#endif
    printf("begun=%d sent=%d cancelled=%d locked=%d kept=%d idle=%d\n", s_begun, s_ended, s_cancelled,
           muse_state_recording_locked(), s_held_count + (s_rec != NULL), muse_state_mode(NULL) == MUSE_MODE_IDLE);
    return 0;
}
