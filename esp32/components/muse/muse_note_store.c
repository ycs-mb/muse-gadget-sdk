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

#include "muse_note_store.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "muse_mem.h"

#define MAGIC 0x3154454eu   /* "NET1" in a dump */
#define BLANK UINT32_MAX
#define HEADER 64
#define PAYLOAD (MUSE_NOTE_SECTOR - HEADER)

/* The start of a sector. Only a note's last sector may hold less than PAYLOAD. */
typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint16_t idx;           /* the sector's place in its note */
    uint16_t len;
    uint32_t ms;            /* of the recording, up to and with this sector */
    uint32_t last;          /* 1 in a finished note's last sector; an interrupted one has none */
    uint32_t zero;
    int64_t recorded_at;
    uint8_t id[MUSE_NOTE_ID_BYTES];
    uint32_t crc;           /* of everything above */
    uint32_t deleted;       /* BLANK, until a note's first sector is overwritten with 0 here */
    uint8_t blank[8];
} header_t;

_Static_assert(sizeof(header_t) == HEADER, "the sector header's layout is on flash");

typedef struct {
    muse_note_info_t info;
    uint32_t start, sectors;
} note_t;

static muse_note_flash_t s_flash;
static uint32_t s_total;        /* sectors; 0: not mounted */
static note_t *s_notes;         /* kept notes, oldest first */
static uint32_t s_count;
static uint32_t s_head;         /* the sector written next */
static uint32_t s_seq;          /* the highest used */
static uint32_t s_replaced;

static uint8_t *s_buf;          /* the sector being filled, its header left blank */
static size_t s_len;            /* payload in it */
static uint32_t s_ms;
static note_t s_rec;            /* the note being recorded, as far as it's on flash */
static bool s_recording, s_failed;

static uint32_t crc32(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t crc = UINT32_MAX;
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) {
            crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
        }
    }
    return ~crc;
}

static bool header_ok(const header_t *h)
{
    return h->magic == MAGIC && h->crc == crc32(h, offsetof(header_t, crc))
           && h->len && h->len <= PAYLOAD && (h->last || h->len == PAYLOAD);
}

static bool read_header(uint32_t sector, header_t *h)
{
    return s_flash.read(s_flash.ctx, sector * MUSE_NOTE_SECTOR, h, sizeof(*h));
}

static bool add_sector(note_t *n, const header_t *h)
{
    n->sectors++;
    n->info.bytes += h->len;
    n->info.ms = h->ms;
    return !h->last;
}

/* Adds the note that starts at `start` to the list, in its place by age. */
static bool find_note(uint32_t start, const header_t *first)
{
    note_t n = { .start = start, .info = { .seq = first->seq, .recorded_at = first->recorded_at } };
    memcpy(n.info.id, first->id, sizeof(n.info.id));
    bool more = add_sector(&n, first);
    while (more && n.sectors < s_total) {
        header_t h;
        if (!read_header((start + n.sectors) % s_total, &h)) {
            return false;
        }
        if (!header_ok(&h) || h.seq != first->seq || h.idx != n.sectors
            || memcmp(h.id, first->id, sizeof(h.id)) != 0) {
            break;   /* interrupted here */
        }
        more = add_sector(&n, &h);
    }
    uint32_t at = s_count++;
    for (; at > 0 && s_notes[at - 1].info.seq > n.info.seq; at--) {
        s_notes[at] = s_notes[at - 1];
    }
    s_notes[at] = n;
    return true;
}

bool muse_note_store_mount(const muse_note_flash_t *flash)
{
    s_total = s_count = s_head = s_seq = s_replaced = 0;
    s_recording = false;
    free(s_notes);
    free(s_buf);
    s_notes = NULL;
    s_buf = NULL;
    uint32_t total = flash->size / MUSE_NOTE_SECTOR;
    if (total < 2 || total > UINT16_MAX) {   /* header_t.idx */
        return false;
    }
    s_notes = heap_caps_malloc(total * sizeof(*s_notes), MUSE_BIG_CAPS);
    s_buf = heap_caps_malloc(MUSE_NOTE_SECTOR, MUSE_BIG_CAPS);
    if (!s_notes || !s_buf) {
        return false;
    }
    s_flash = *flash;
    s_total = total;
    uint32_t last_idx = 0;
    for (uint32_t i = 0; i < total; i++) {
        header_t h;
        if (!read_header(i, &h) || (header_ok(&h) && !h.idx && h.deleted == BLANK && !find_note(i, &h))) {
            s_total = s_count = 0;
            return false;
        }
        /* Go on after the newest note, deleted or not, so the flash wears evenly. */
        if (header_ok(&h) && (h.seq > s_seq || (h.seq == s_seq && h.idx >= last_idx))) {
            s_seq = h.seq;
            last_idx = h.idx;
            s_head = (i + 1) % total;
        }
    }
    return true;
}

static note_t *find(uint32_t seq)
{
    for (uint32_t i = 0; i < s_count; i++) {
        if (s_notes[i].info.seq == seq) {
            return &s_notes[i];
        }
    }
    return NULL;
}

static void forget(note_t *n)
{
    memmove(n, n + 1, (size_t)(&s_notes[--s_count] - n) * sizeof(*n));
}

/* So that the next mount doesn't find the note. If the word can't be written, erasing may still work. */
static bool mark_deleted(uint32_t start)
{
    static const uint32_t zero;
    uint32_t at = start * MUSE_NOTE_SECTOR;
    return s_flash.write(s_flash.ctx, at + offsetof(header_t, deleted), &zero, sizeof(zero))
           || s_flash.erase(s_flash.ctx, at);
}

/*
 * Empties a sector for the note being recorded; a kept note there goes, the
 * whole of it. Its header is spoiled first: an erase cut short could otherwise
 * bring a deleted note back by clearing just the mark.
 */
static bool claim(uint32_t sector)
{
    for (uint32_t i = 0; i < s_count; i++) {
        note_t *n = &s_notes[i];
        if ((sector + s_total - n->start) % s_total < n->sectors) {
            if (sector != n->start) {   /* not expected: the head meets a note at its start */
                mark_deleted(n->start);
            }
            forget(n);
            s_replaced++;
            break;
        }
    }
    uint32_t at = sector * MUSE_NOTE_SECTOR;
    header_t h;
    if (read_header(sector, &h) && header_ok(&h)) {
        memset(&h, 0, sizeof(h));
        s_flash.write(s_flash.ctx, at, &h, sizeof(h));
    }
    return s_flash.erase(s_flash.ctx, at);
}

static bool flush(bool last)
{
    if (s_failed || s_rec.sectors == s_total) {
        s_failed = true;
        return false;
    }
    header_t h = {
        .magic = MAGIC,
        .seq = s_rec.info.seq,
        .idx = (uint16_t)s_rec.sectors,
        .len = (uint16_t)s_len,
        .ms = s_ms,
        .last = last,
        .recorded_at = s_rec.info.recorded_at,
        .deleted = BLANK,
    };
    memcpy(h.id, s_rec.info.id, sizeof(h.id));
    memset(h.blank, 0xff, sizeof(h.blank));
    h.crc = crc32(&h, offsetof(header_t, crc));
    uint32_t sector = s_head, at = sector * MUSE_NOTE_SECTOR;
    /* On past a sector that fails, so the next note gets another one. */
    s_head = (s_head + 1) % s_total;
    if (!claim(sector) || !s_flash.write(s_flash.ctx, at + HEADER, s_buf, s_len)
        || !s_flash.write(s_flash.ctx, at, &h, sizeof(h))) {
        s_failed = true;
        return false;
    }
    if (!s_rec.sectors) {
        s_rec.start = sector;
    }
    add_sector(&s_rec, &h);
    s_len = 0;
    return true;
}

bool muse_note_store_begin(const uint8_t id[MUSE_NOTE_ID_BYTES], int64_t recorded_at)
{
    if (!s_total || s_recording) {
        return false;
    }
    s_rec = (note_t){ .info = { .seq = ++s_seq, .recorded_at = recorded_at } };
    memcpy(s_rec.info.id, id, sizeof(s_rec.info.id));
    s_len = 0;
    s_ms = 0;
    s_recording = true;
    s_failed = false;
    return true;
}

bool muse_note_store_append(const void *data, size_t len, uint32_t ms)
{
    const uint8_t *p = data;
    if (!s_recording || s_failed) {
        return false;
    }
    while (len) {
        /* A full sector waits for more, so that the note's last one can be marked as it's written. */
        if (s_len == PAYLOAD && !flush(false)) {
            return false;
        }
        size_t n = len < PAYLOAD - s_len ? len : PAYLOAD - s_len;
        memcpy(s_buf + s_len, p, n);
        s_len += n;
        p += n;
        len -= n;
    }
    s_ms = ms;
    return true;
}

bool muse_note_store_finish(void)
{
    if (!s_recording) {
        return false;
    }
    if (s_len) {
        flush(true);   /* failing, the note ends before it, like an interrupted one */
    }
    s_recording = false;
    if (!s_rec.sectors) {
        return false;
    }
    s_notes[s_count++] = s_rec;
    return true;
}

void muse_note_store_cancel(void)
{
    if (s_recording && s_rec.sectors) {
        mark_deleted(s_rec.start);
    }
    s_recording = false;
}

bool muse_note_store_next(uint32_t seq, muse_note_info_t *out)
{
    for (uint32_t i = 0; i < s_count; i++) {
        if (s_notes[i].info.seq > seq) {
            *out = s_notes[i].info;
            return true;
        }
    }
    return false;
}

size_t muse_note_store_read(uint32_t seq, uint32_t at, void *buf, size_t len)
{
    const note_t *n = find(seq);
    if (!n || at >= n->info.bytes) {
        return 0;
    }
    if (len > n->info.bytes - at) {
        len = n->info.bytes - at;
    }
    for (size_t done = 0; done < len;) {
        uint32_t pos = at + done, off = pos % PAYLOAD;
        size_t part = len - done < PAYLOAD - off ? len - done : PAYLOAD - off;
        uint32_t sector = (n->start + pos / PAYLOAD) % s_total;
        if (!s_flash.read(s_flash.ctx, sector * MUSE_NOTE_SECTOR + HEADER + off, (uint8_t *)buf + done, part)) {
            return 0;
        }
        done += part;
    }
    return len;
}

bool muse_note_store_delete(uint32_t seq)
{
    note_t *n = find(seq);
    if (!n) {
        return false;
    }
    uint32_t start = n->start;
    forget(n);
    return mark_deleted(start);
}

void muse_note_store_stats(muse_note_stats_t *out)
{
    uint32_t used = s_recording ? s_rec.sectors : 0;
    uint32_t ahead = s_total - used;
    *out = (muse_note_stats_t){ .notes = (int)s_count, .replaced = s_replaced };
    for (uint32_t i = 0; i < s_count; i++) {
        uint32_t gap = (s_notes[i].start + s_total - s_head) % s_total;
        ahead = gap < ahead ? gap : ahead;
        used += s_notes[i].sectors;
        out->ms += s_notes[i].info.ms;
    }
    out->used = used * MUSE_NOTE_SECTOR;
    out->size = s_total * MUSE_NOTE_SECTOR;
    out->ahead = ahead * PAYLOAD;
}
