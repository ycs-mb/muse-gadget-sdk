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

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

/*
 * Dictaphone notes (CONFIG_MUSE_DICTAPHONE, CGOTCHI-22): records speech as Opus
 * into flash and sends each note to the receiver on the home network as soon as
 * it's done. A note leaves the flash only once the receiver has said it has it.
 * What the two say to each other is in DICTAPHONE.md.
 */

#define MUSE_NOTE_MAX_SECS (5 * 60)

/* ---- Recording (voice task only) ---- */

/* False if there is nowhere to keep a note. */
bool muse_notes_begin(void);
/* 16 kHz mono; never waits for the flash. */
void muse_notes_audio(const int16_t *pcm, size_t frames);
typedef enum {
    MUSE_NOTE_NOT_SAVED,
    MUSE_NOTE_SAVED_PART,    /* some of it is missing; the screen and the receiver are told */
    MUSE_NOTE_SAVED,
} muse_notes_saved_t;

/* Keeps the note, or forgets it. `whole`: the microphone gave all there was to hear. Returns once
 * the note is safe in flash, which takes seconds if older ones have to make room for a long one. */
muse_notes_saved_t muse_notes_end(bool keep, bool whole);

/* ---- For the screen ---- */

typedef enum {
    MUSE_NOTES_IDLE,          /* nothing to send */
    MUSE_NOTES_NOT_SET,       /* notes are kept: no receiver is set up */
    MUSE_NOTES_SENDING,
    MUSE_NOTES_NO_WIFI,
    MUSE_NOTES_UNREACHABLE,   /* the receiver didn't answer, or isn't the one set up; trying again */
    MUSE_NOTES_DENIED,        /* it doesn't take our token */
    MUSE_NOTES_REFUSED,       /* it won't take this note; it stays, and is tried again later */
    MUSE_NOTES_STUCK,         /* it has the note, but the flash won't delete it; trying again */
} muse_notes_send_t;

typedef struct {
    bool storage;             /* false: there's nowhere to keep notes */
    int waiting;              /* notes kept, not yet delivered */
    uint32_t waiting_ms;      /* their length */
    int partial;              /* how many of them miss some of the recording */
    int used_pct;             /* of the storage, 0..100; 80 and up is worth a warning */
    bool replaces_oldest;     /* a full-length note now would push out the oldest one */
    uint32_t replaced;        /* notes pushed out since boot */
    uint32_t delivered;       /* and delivered and deleted: a change is a tick to show */
    int send_pct;             /* of the note going now, 0..100 */
    muse_notes_send_t send;
} muse_notes_status_t;

/* Cheap and safe from any task. */
void muse_notes_status(muse_notes_status_t *out);

/* True while a restart would lose a recording: from its start until it's in flash, including what
 * waits in PSRAM for older notes to make room. */
bool muse_notes_unsaved(void);
/* The part of that after the recording ended. */
bool muse_notes_saving(void);
/* When the last recording began (esp_timer time), and the samples it lost. */
void muse_notes_last_start(int64_t *began_us, size_t *dropped);

/* ---- For the rest of the firmware, on any board ---- */

#if CONFIG_MUSE_DICTAPHONE
/* Finds the notes kept from before and starts sending them. Call once, with settings loaded. */
esp_err_t muse_notes_start(void);
/* A note is going, or the receiver is being called: worth full power. */
bool muse_notes_sending(void);
/* That, or a recent note is waiting: stay on Wi-Fi with the screen off. */
bool muse_notes_busy(void);
/* The receiver, Wi-Fi or the screen may be back: try now rather than after the wait. */
void muse_notes_retry(void);
#else
static inline esp_err_t muse_notes_start(void) { return ESP_OK; }
static inline bool muse_notes_sending(void) { return false; }
static inline bool muse_notes_busy(void) { return false; }
static inline void muse_notes_retry(void) { }
#endif
