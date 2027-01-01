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

/*
 * Dictaphone notes in flash: a ring of 4 KB sectors, oldest note first. A note
 * is written as it's recorded, so one cut short by a reset is still there
 * after it, up to the last full sector. When the ring is full, a new note
 * takes the oldest one's place, but only once it's kept: a recording that has
 * used up the free sectors goes on in RAM, so cancelling it costs no other note.
 *
 * Each sector carries its note's ID and place, so mounting reads headers only
 * and there is no index to keep. A sector's header is written last, and that is
 * what makes it count.
 *
 * Plain C on a flash the caller provides, for the host tests. Not thread-safe:
 * muse_notes.c takes a lock around every call.
 */

#define MUSE_NOTE_SECTOR 4096
#define MUSE_NOTE_ID_BYTES 16

typedef struct {
    uint32_t size;      /* whole sectors */
    void *ctx;
    bool (*read)(void *ctx, uint32_t at, void *buf, size_t len);
    bool (*write)(void *ctx, uint32_t at, const void *buf, size_t len);   /* only clears bits */
    bool (*erase)(void *ctx, uint32_t at);                                /* one sector, to 0xFF */
} muse_note_flash_t;

typedef enum {
    MUSE_NOTE_KEPT,
    /* Both only if the flash wouldn't let go of the note: it's to be deleted again, not sent. */
    MUSE_NOTE_DELIVERED,
    MUSE_NOTE_CANCELLED,
} muse_note_state_t;

typedef struct {
    uint32_t seq;       /* names the note here; later notes have higher ones */
    uint8_t id[MUSE_NOTE_ID_BYTES];
    int64_t recorded_at;    /* Unix time, or 0 if the clock wasn't set */
    uint32_t ms;
    uint32_t bytes;
    bool partial;           /* some of the recording is missing */
    muse_note_state_t state;
} muse_note_info_t;

typedef struct {
    int notes;          /* kept, without the one being recorded */
    int partial;        /* of them */
    uint32_t ms;
    uint32_t used;      /* bytes of flash in kept notes, and the one being recorded */
    uint32_t size;
    uint32_t ahead;     /* bytes that can be recorded before a kept note has to go */
    uint32_t replaced;  /* notes that made room for newer ones since mounting */
} muse_note_stats_t;

/* Finds the notes. False if the flash can't be read or there's no memory for the list. */
bool muse_note_store_mount(const muse_note_flash_t *flash);

/* ---- The note being recorded: one at a time ---- */

bool muse_note_store_begin(const uint8_t id[MUSE_NOTE_ID_BYTES], int64_t recorded_at);
/* `ms` is how much of the recording is in once this is. False: the flash failed, and the
 * note ends with what was written before. */
bool muse_note_store_append(const void *data, size_t len, uint32_t ms);
/* Keeps it, now in the place of older notes if it has to. `whole`: nothing of the recording was
 * lost on the way here; what the flash then loses the store sees itself. False if nothing could be kept,
 * and if not NULL, `kept` says what was. */
bool muse_note_store_finish(bool whole, muse_note_info_t *kept);
/* Forgets it. */
void muse_note_store_cancel(void);

/* ---- Kept notes ---- */

/* The oldest note after `seq` (0: the oldest of all). */
bool muse_note_store_next(uint32_t seq, muse_note_info_t *out);
/* Bytes read, less than `len` only at the end; 0 there, or if the note is gone. */
size_t muse_note_store_read(uint32_t seq, uint32_t at, void *buf, size_t len);
/* False: it couldn't be deleted for good, and would be back after a restart. It stays in the
 * list, as MUSE_NOTE_DELIVERED, to try again. */
bool muse_note_store_delete(uint32_t seq);
void muse_note_store_stats(muse_note_stats_t *out);
