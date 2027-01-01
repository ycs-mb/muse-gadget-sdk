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

/* The note store on a fake NOR flash that loses power, for test_muse_note_store.py. */

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"

#include "muse_note_store.h"

#define PAYLOAD 4032        /* what a sector holds after its header */
#define MAX_SECTORS 64

#define CHECK(x)                                                                                  \
    do {                                                                                          \
        if (!(x)) {                                                                               \
            fprintf(stderr, "%s:%d: %s [%s]\n", __FILE__, __LINE__, #x, s_where);                 \
            exit(1);                                                                              \
        }                                                                                         \
    } while (0)

static char s_where[96] = "";

static uint32_t s_rand = 1;

static uint32_t rnd(uint32_t below)
{
    s_rand ^= s_rand << 13;
    s_rand ^= s_rand >> 17;
    s_rand ^= s_rand << 5;
    return s_rand % below;
}

static bool s_no_memory;

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    (void)caps;
    return s_no_memory ? NULL : malloc(size);
}

/* ---- The flash ---- */

/* What the write or erase that the power fails in still does. */
typedef enum { CUT_NOTHING, CUT_FIRST_HALF, CUT_SECOND_HALF, CUT_SCATTERED, CUT_HEADER_END, CUT_ALL, CUTS } cut_t;

static uint8_t s_mem[MAX_SECTORS * MUSE_NOTE_SECTOR];
static uint32_t s_erases[MAX_SECTORS];
static long s_ops, s_cut_at = -1;   /* writes and erases so far; the one the power fails in */
static cut_t s_cut;
static jmp_buf s_power;
static bool s_deaf;                 /* it takes writes and erases, and does nothing */
static int s_bad_erase = -1, s_bad_write = -1, s_bad_read = -1;   /* sectors */

static bool cut_reaches(size_t i, size_t len)
{
    switch (s_cut) {
    case CUT_FIRST_HALF: return i < len / 2;
    case CUT_SECOND_HALF: return i >= len / 2;
    case CUT_SCATTERED: return rnd(2);
    case CUT_HEADER_END: return i >= 48 && i < 64;   /* the CRC and the deleted word */
    case CUT_ALL: return true;
    default: return false;
    }
}

static void power(uint8_t *at, const uint8_t *data, size_t len)
{
    if (s_deaf) {
        return;
    }
    bool cut = s_ops++ == s_cut_at;
    for (size_t i = 0; i < len; i++) {
        if (!cut || cut_reaches(i, len)) {
            at[i] = data ? data[i] : 0xff;
        }
    }
    if (cut) {
        s_cut_at = -1;
        longjmp(s_power, 1);
    }
}

static bool flash_read(void *ctx, uint32_t at, void *buf, size_t len)
{
    const muse_note_flash_t *f = ctx;
    CHECK(at + len <= f->size);
    memcpy(buf, s_mem + at, len);
    return (int)(at / MUSE_NOTE_SECTOR) != s_bad_read;
}

static bool flash_write(void *ctx, uint32_t at, const void *buf, size_t len)
{
    const muse_note_flash_t *f = ctx;
    const uint8_t *data = buf;
    CHECK(at + len <= f->size);
    if ((int)(at / MUSE_NOTE_SECTOR) == s_bad_write) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        CHECK((s_mem[at + i] & data[i]) == data[i]);   /* NOR: a write only clears bits */
    }
    power(s_mem + at, data, len);
    return true;
}

static bool flash_erase(void *ctx, uint32_t at)
{
    const muse_note_flash_t *f = ctx;
    CHECK(at % MUSE_NOTE_SECTOR == 0 && at < f->size);
    if ((int)(at / MUSE_NOTE_SECTOR) == s_bad_erase) {
        return false;
    }
    s_erases[at / MUSE_NOTE_SECTOR]++;
    power(s_mem + at, NULL, MUSE_NOTE_SECTOR);
    return true;
}

static muse_note_flash_t s_flash = { .ctx = &s_flash, .read = flash_read, .write = flash_write, .erase = flash_erase };

static void mount(void)
{
    CHECK(muse_note_store_mount(&s_flash));
}

static void fresh(uint32_t sectors)
{
    s_flash.size = sectors * MUSE_NOTE_SECTOR;
    memset(s_mem, 0xff, sizeof(s_mem));
    memset(s_erases, 0, sizeof(s_erases));
    s_ops = 0;
    s_cut_at = -1;
    s_bad_erase = s_bad_write = s_bad_read = -1;
    mount();
}

/* ---- Notes that can be told apart ---- */

static void make_id(uint32_t n, uint8_t id[MUSE_NOTE_ID_BYTES])
{
    for (uint32_t i = 0; i < MUSE_NOTE_ID_BYTES; i++) {
        id[i] = (uint8_t)(n >> i % 4 * 8 ^ i * 37);
    }
}

static uint32_t note_of(const muse_note_info_t *info)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < 4; i++) {
        n |= (uint32_t)(uint8_t)(info->id[i] ^ i * 37) << i * 8;
    }
    uint8_t id[MUSE_NOTE_ID_BYTES];
    make_id(n, id);
    CHECK(memcmp(id, info->id, sizeof(id)) == 0);
    return n;
}

static uint8_t content(uint32_t n, uint32_t at)
{
    return (uint8_t)(n * 31 + at + at / 251 * 7);
}

static uint32_t ms_of(uint32_t bytes)
{
    return bytes / 2;
}

static bool begin(uint32_t n)
{
    uint8_t id[MUSE_NOTE_ID_BYTES];
    make_id(n, id);
    return muse_note_store_begin(id, 1700000000LL + n);
}

/* Appends the note's bytes from *at on, in packets, and keeps *at current for when the power fails. */
static bool append(uint32_t n, volatile uint32_t *at, uint32_t to, uint32_t packet)
{
    uint8_t buf[9000];
    while (*at < to) {
        uint32_t len = to - *at < packet ? to - *at : packet;
        for (uint32_t i = 0; i < len; i++) {
            buf[i] = content(n, *at + i);
        }
        if (!muse_note_store_append(buf, len, ms_of(*at + len))) {
            return false;
        }
        *at += len;
    }
    return true;
}

static bool record(uint32_t n, uint32_t bytes)
{
    volatile uint32_t at = 0;
    CHECK(begin(n));
    append(n, &at, bytes, 120);
    return muse_note_store_finish(true, NULL);
}

static void check_content(const muse_note_info_t *info)
{
    static uint8_t buf[MAX_SECTORS * MUSE_NOTE_SECTOR];
    uint32_t n = note_of(info);
    CHECK(info->recorded_at == 1700000000LL + n);
    CHECK(muse_note_store_read(info->seq, 0, buf, sizeof(buf)) == info->bytes);
    for (uint32_t i = 0; i < info->bytes; i++) {
        CHECK(buf[i] == content(n, i));
    }
    /* In pieces, across sectors and past the end. */
    uint32_t at = rnd(info->bytes), len = 1 + rnd(6000);
    size_t got = muse_note_store_read(info->seq, at, buf, len);
    CHECK(got == (len < info->bytes - at ? len : info->bytes - at));
    for (uint32_t i = 0; i < got; i++) {
        CHECK(buf[i] == content(n, at + i));
    }
    CHECK(muse_note_store_read(info->seq, info->bytes, buf, 1) == 0);
}

/* The notes kept, by number, as "1 2 5". */
static const char *kept(void)
{
    static char out[1024];
    size_t len = 0;
    out[0] = '\0';
    muse_note_info_t info = { 0 };
    while (muse_note_store_next(info.seq, &info)) {
        check_content(&info);
        len += (size_t)snprintf(out + len, sizeof(out) - len, "%s%u", len ? " " : "", (unsigned)note_of(&info));
    }
    return out;
}

static void check_kept(const char *want, int line)
{
    for (int i = 0; i < 2; i++) {   /* now, and after a restart */
        const char *got = kept();
        if (strcmp(got, want) != 0) {
            fprintf(stderr, "line %d: kept \"%s\"%s, not \"%s\"\n", line, got, i ? " after a restart" : "", want);
            exit(1);
        }
        mount();
    }
}
#define KEPT(want) check_kept(want, __LINE__)

static muse_note_info_t info_of(uint32_t n)
{
    muse_note_info_t info = { 0 };
    while (muse_note_store_next(info.seq, &info)) {
        if (note_of(&info) == n) {
            return info;
        }
    }
    CHECK(!"note kept");
    return info;
}

static muse_note_stats_t stats(void)
{
    muse_note_stats_t s;
    muse_note_store_stats(&s);
    return s;
}

/* ---- Random use, compared with a list of what should be there ---- */

typedef struct {
    uint32_t n, seq, bytes;
    bool partial;
} kept_t;

typedef enum { STEP_RECORD, STEP_CANCEL, STEP_DELETE, STEP_RESTART } step_t;

static struct {
    kept_t notes[MAX_SECTORS];
    int count;
    uint32_t n;             /* the newest note */
    uint32_t top_seq;
    step_t step;            /* under way */
    uint32_t bytes;         /* of the note being recorded, */
    volatile uint32_t at;   /* and how many are in */
    uint32_t ahead;         /* before it */
    bool keeping;           /* all of it is in: older notes may go now */
    int target;             /* being deleted */
    bool replaced;          /* a note, ever */
} m;

static uint32_t sectors(uint32_t bytes)
{
    return (bytes + PAYLOAD - 1) / PAYLOAD;
}

static void model_drop(int i)
{
    memmove(&m.notes[i], &m.notes[i + 1], (size_t)(--m.count - i) * sizeof(m.notes[0]));
}

static void model_start(uint32_t size)
{
    fresh(size);
    memset(&m, 0, sizeof(m));
}

/* `wrote`: sectors the step may have started on. */
static void model_replaced(uint32_t wrote)
{
    wrote = m.keeping ? wrote : 0;
    muse_note_info_t oldest;
    bool any = muse_note_store_next(0, &oldest);
    int gone = 0;
    while (m.count && (!any || m.notes[0].seq < oldest.seq)) {
        model_drop(0);
        gone++;
    }
    CHECK(!gone || wrote * PAYLOAD > m.ahead);   /* only when there's no other room */
    m.replaced |= gone > 0;
}

static void model_check(void)
{
    muse_note_info_t info = { 0 };
    uint32_t used = 0, ms = 0;
    for (int i = 0; i < m.count; i++) {
        CHECK(muse_note_store_next(info.seq, &info));
        CHECK(note_of(&info) == m.notes[i].n && info.seq == m.notes[i].seq && info.bytes == m.notes[i].bytes
              && info.partial == m.notes[i].partial && info.state == MUSE_NOTE_KEPT);
        check_content(&info);
        used += sectors(info.bytes);
        ms += info.ms;
    }
    CHECK(!muse_note_store_next(info.seq, &info));
    muse_note_stats_t s = stats();
    CHECK(s.notes == m.count && s.used == used * MUSE_NOTE_SECTOR && s.size == s_flash.size && s.ms == ms);
    CHECK(s.ahead <= (s.size - s.used) / MUSE_NOTE_SECTOR * PAYLOAD);
}

static void model_add(void)
{
    muse_note_info_t info = info_of(m.n);
    CHECK(info.seq > m.top_seq && info.ms <= ms_of(m.at));
    m.top_seq = info.seq;
    m.notes[m.count++] = (kept_t){ .n = m.n, .seq = info.seq, .bytes = info.bytes, .partial = info.partial };
    CHECK(info.partial == (info.bytes < m.bytes));
}

static void model_step(void)
{
    uint32_t dice = rnd(20);
    m.step = dice < 12 ? STEP_RECORD : dice < 14 ? STEP_CANCEL : dice < 18 && m.count ? STEP_DELETE : STEP_RESTART;
    if (m.step == STEP_DELETE) {
        m.target = (int)rnd((uint32_t)m.count);
        CHECK(muse_note_store_delete(m.notes[m.target].seq));
        model_drop(m.target);
    } else if (m.step == STEP_RESTART) {
        mount();
    } else {
        uint32_t total = s_flash.size / MUSE_NOTE_SECTOR;
        m.n++;
        m.at = 0;
        m.ahead = stats().ahead;
        m.keeping = false;
        m.bytes = 1 + rnd((rnd(6) ? total / 2 : total + 2) * PAYLOAD);
        if (!rnd(4)) {
            m.bytes = sectors(m.bytes) * PAYLOAD;
        }
        CHECK(begin(m.n));
        bool all = append(m.n, &m.at, m.bytes, rnd(8) ? 1 + rnd(400) : 1 + rnd(9000));
        bool fits = m.bytes <= total * PAYLOAD;   /* or it's cut short */
        CHECK(all || !fits);
        if (m.step == STEP_CANCEL) {
            muse_note_store_cancel();
            model_replaced(sectors(m.at));
        } else {
            m.keeping = true;
            CHECK(muse_note_store_finish(true, NULL));
            model_replaced(sectors(m.at) + !all);
            model_add();
            CHECK(m.notes[m.count - 1].bytes == (fits ? m.bytes : total * PAYLOAD));
        }
    }
    model_check();
}

/* After the power failed in a step: what had been there is, and the step is done, undone, or cut short. */
static void model_recover(void)
{
    mount();
    muse_note_info_t info;
    if (m.step == STEP_DELETE) {
        bool there = m.target ? muse_note_store_next(m.notes[m.target - 1].seq, &info) : muse_note_store_next(0, &info);
        if (!there || info.seq != m.notes[m.target].seq) {
            model_drop(m.target);
        }
    } else if (m.step != STEP_RESTART) {
        model_replaced(sectors(m.at) + 3);   /* the packet that was going in isn't counted in m.at */
        uint32_t last = m.count ? m.notes[m.count - 1].seq : 0;
        bool there = muse_note_store_next(last, &info);
        /* All but what was waiting for its sector to fill, or for the note to be kept. */
        uint32_t safe = m.at < m.ahead + PAYLOAD ? m.at : m.ahead + PAYLOAD;
        CHECK(there || m.step == STEP_CANCEL || safe <= PAYLOAD);
        if (there) {
            CHECK(note_of(&info) == m.n && info.bytes <= m.bytes && info.bytes + PAYLOAD >= safe);
            m.top_seq = info.seq > m.top_seq ? info.seq - 1 : m.top_seq;
            m.at = info.bytes > m.at ? info.bytes : m.at;
            model_add();
        }
    }
    model_check();
}

/* ---- The tests ---- */

/* False: the power failed. In a function of its own, so longjmp spoils nobody's variables. */
static bool stays_on(void (*run)(void))
{
    if (setjmp(s_power)) {
        return false;
    }
    run();
    return true;
}

static void model_steps(void)
{
    for (int i = 0; i < 14; i++) {
        model_step();
    }
}

/* Cuts the power in every write and erase of a stretch of random use, in every way. */
static void test_power_cuts(uint32_t seed)
{
    long cuts = 0;
    bool replaced = false;
    for (int cut = 0; cut < CUTS; cut++) {
        for (long at = 0;; at++) {
            s_rand = seed;
            model_start(6);
            s_cut = (cut_t)cut;
            s_cut_at = at;
            snprintf(s_where, sizeof(s_where), "seed %u, power cut %d in operation %ld", (unsigned)seed, cut, at);
            if (stays_on(model_steps)) {
                break;
            }
            model_recover();
            model_steps();   /* and it still works */
            replaced |= m.replaced;
            cuts++;
        }
    }
    CHECK(replaced);
    printf("%ld cuts\n", cuts);
}

/* Long random use, the power failing now and then. */
static void test_soak(uint32_t seed)
{
    int cuts = 0;
    s_rand = seed;
    model_start(2 + rnd(20));
    for (int i = 0; i < 3000; i++) {
        snprintf(s_where, sizeof(s_where), "seed %u, step %d", (unsigned)seed, i);
        if (s_cut_at < 0 && !rnd(5)) {
            s_cut = (cut_t)rnd(CUTS);
            s_cut_at = s_ops + rnd(20);
        }
        if (!stays_on(model_step)) {
            cuts++;
            model_recover();
        }
    }
    CHECK(cuts > 100);
    printf("%d cuts\n", cuts);
}

static void test_ring(void)
{
    fresh(8);
    KEPT("");
    CHECK(record(1, 2 * PAYLOAD) && record(2, 3 * PAYLOAD) && record(3, 2 * PAYLOAD));
    KEPT("1 2 3");
    CHECK(stats().ahead == PAYLOAD && stats().used == 7 * MUSE_NOTE_SECTOR);
    /* Fits in what is left: nobody goes. */
    CHECK(record(4, PAYLOAD));
    CHECK(stats().ahead == 0 && stats().replaced == 0);
    KEPT("1 2 3 4");
    /* One byte too many for note 1's place takes note 2 as well, the whole of it. */
    CHECK(record(5, 2 * PAYLOAD + 1));
    CHECK(stats().replaced == 2 && stats().ahead == 2 * PAYLOAD);
    KEPT("3 4 5");
    /* A hole that deleting leaves isn't used until the ring comes round to it. */
    CHECK(muse_note_store_delete(info_of(4).seq));
    KEPT("3 5");
    CHECK(stats().ahead == 2 * PAYLOAD && stats().used == 5 * MUSE_NOTE_SECTOR);
    CHECK(record(6, 2 * PAYLOAD) && record(7, 3 * PAYLOAD));
    KEPT("5 6 7");
    CHECK(stats().ahead == 0);
}

static void test_out_of_order_delete(void)
{
    fresh(8);
    for (uint32_t n = 1; n <= 5; n++) {
        CHECK(record(n, PAYLOAD + 5));   /* note 5 takes note 1's place */
    }
    KEPT("2 3 4 5");
    uint32_t seq = info_of(3).seq;
    CHECK(muse_note_store_delete(seq));
    CHECK(!muse_note_store_delete(seq));
    uint8_t byte;
    CHECK(muse_note_store_read(seq, 0, &byte, 1) == 0);
    muse_note_info_t info;
    CHECK(muse_note_store_next(seq, &info) && note_of(&info) == 4);   /* going through the list goes on */
    KEPT("2 4 5");
    CHECK(muse_note_store_delete(info_of(5).seq));
    KEPT("2 4");
    CHECK(muse_note_store_delete(info_of(2).seq) && muse_note_store_delete(info_of(4).seq));
    KEPT("");
    CHECK(stats().used == 0 && stats().notes == 0 && stats().ms == 0 && stats().ahead == 8 * PAYLOAD);
}

static void test_sequence(void)
{
    fresh(8);
    CHECK(record(1, 100) && record(2, 100));
    uint32_t seq = info_of(2).seq;
    CHECK(muse_note_store_delete(info_of(1).seq) && muse_note_store_delete(seq));
    mount();
    CHECK(record(3, 100) && info_of(3).seq > seq);
    CHECK(s_erases[2] == 1 && s_erases[0] == 1);   /* in the next sector, not back at the first */
}

static void test_wear(void)
{
    fresh(10);
    for (uint32_t n = 1; n <= 600; n++) {
        CHECK(record(n, 1 + n * 977 % (4 * PAYLOAD)));
        if (n % 3) {
            CHECK(muse_note_store_delete(info_of(n).seq));
        }
        if (n % 5 == 0) {
            mount();
        }
    }
    uint32_t least = UINT32_MAX, most = 0;
    for (int i = 0; i < 10; i++) {
        least = s_erases[i] < least ? s_erases[i] : least;
        most = s_erases[i] > most ? s_erases[i] : most;
    }
    CHECK(most - least <= 1);
}

static void test_edges(void)
{
    uint8_t byte = 0, id[MUSE_NOTE_ID_BYTES] = { 0 };
    muse_note_info_t info;
    /* Before mounting, and on a region too small. */
    CHECK(!muse_note_store_begin(id, 0) && !muse_note_store_append(&byte, 1, 1) && !muse_note_store_finish(true, NULL));
    CHECK(!muse_note_store_next(0, &info) && !muse_note_store_delete(1) && !muse_note_store_read(1, 0, &byte, 1));
    CHECK(stats().size == 0);
    muse_note_store_cancel();
    s_flash.size = MUSE_NOTE_SECTOR;
    CHECK(!muse_note_store_mount(&s_flash));

    fresh(4);
    CHECK(!muse_note_store_append(&byte, 1, 1) && !muse_note_store_finish(true, NULL));
    /* Nothing in it: nothing kept, or even written. */
    CHECK(begin(1) && !begin(2) && !muse_note_store_finish(true, NULL));
    CHECK(s_ops == 0);
    KEPT("");
    /* One byte; a full sector; a byte more. All of it in one go, and in pieces. */
    CHECK(record(3, 1));
    CHECK(record(4, PAYLOAD));
    CHECK(stats().used == 2 * MUSE_NOTE_SECTOR);
    CHECK(record(5, PAYLOAD + 1));
    CHECK(stats().used == 4 * MUSE_NOTE_SECTOR);
    KEPT("3 4 5");
    CHECK(info_of(5).ms == ms_of(PAYLOAD + 1) && info_of(5).bytes == PAYLOAD + 1);
    /* Cancelled, before and after its first sector was written. */
    fresh(4);
    volatile uint32_t at = 0;
    CHECK(begin(6) && append(6, &at, 100, 100));
    muse_note_store_cancel();
    CHECK(s_ops == 0);
    at = 0;
    CHECK(begin(7) && append(7, &at, 2 * PAYLOAD + 1, 100));
    CHECK(stats().used == 2 * MUSE_NOTE_SECTOR && stats().notes == 0 && stats().ahead == 2 * PAYLOAD);
    muse_note_store_cancel();
    CHECK(stats().used == 0);
    KEPT("");
}

/* A reset in the middle of a recording keeps its full sectors. */
static void test_interrupted(void)
{
    fresh(6);
    volatile uint32_t at = 0;
    CHECK(begin(1) && append(1, &at, 3 * PAYLOAD + 200, 120));
    CHECK(stats().used == 3 * MUSE_NOTE_SECTOR && stats().notes == 0 && stats().ahead == 3 * PAYLOAD);
    CHECK(strcmp(kept(), "") == 0);
    mount();
    KEPT("1");
    muse_note_info_t info = info_of(1);
    CHECK(info.bytes == 3 * PAYLOAD && info.ms <= ms_of(info.bytes) && info.ms > ms_of(info.bytes) - 120);
    /* The next one doesn't run into it. */
    CHECK(record(2, PAYLOAD));
    KEPT("1 2");
    /* Cancelled, it's gone for good. */
    at = 0;
    CHECK(begin(3) && append(3, &at, PAYLOAD + 1, 120));
    muse_note_store_cancel();
    KEPT("1 2");
}

/* Until a note is kept, it takes no other's place, however long it gets. */
static void test_cancel_when_full(void)
{
    fresh(8);
    CHECK(record(1, 3 * PAYLOAD) && record(2, 3 * PAYLOAD));
    volatile uint32_t at = 0;
    CHECK(begin(3) && append(3, &at, 7 * PAYLOAD + 10, 120));
    CHECK(stats().used == 8 * MUSE_NOTE_SECTOR && stats().ahead == 0 && stats().notes == 2);
    muse_note_store_cancel();
    CHECK(stats().replaced == 0);
    KEPT("1 2");
    /* Nor does the next one: it has the room the cancelled one had. */
    CHECK(stats().ahead == 2 * PAYLOAD);

    /* A reset in such a recording leaves the others, and what there was room for. */
    at = 0;
    CHECK(begin(4) && append(4, &at, 7 * PAYLOAD + 10, 120));
    mount();
    KEPT("1 2 4");
    CHECK(info_of(4).bytes == 2 * PAYLOAD && info_of(4).partial);

    /* As the others are delivered, their room is used at once. */
    fresh(8);
    CHECK(record(1, 3 * PAYLOAD) && record(2, 4 * PAYLOAD));
    at = 0;
    CHECK(begin(3) && append(3, &at, 3 * PAYLOAD + 10, 120));
    CHECK(stats().used == 8 * MUSE_NOTE_SECTOR);
    CHECK(muse_note_store_delete(info_of(1).seq) && stats().used == 5 * MUSE_NOTE_SECTOR);
    CHECK(append(3, &at, 4 * PAYLOAD + 10, 120) && stats().used == 8 * MUSE_NOTE_SECTOR);
    CHECK(muse_note_store_finish(true, NULL) && stats().replaced == 1);
    KEPT("3");
    CHECK(info_of(3).bytes == 4 * PAYLOAD + 10 && !info_of(3).partial);
}

/* What is missing is said, now and after a restart. */
static void test_partial(void)
{
    fresh(8);
    muse_note_info_t info;
    volatile uint32_t at = 0;
    CHECK(begin(1) && append(1, &at, PAYLOAD + 10, 120) && muse_note_store_finish(true, &info));
    CHECK(!info.partial && note_of(&info) == 1);
    at = 0;
    CHECK(begin(2) && append(2, &at, PAYLOAD + 10, 120) && muse_note_store_finish(false, &info));
    CHECK(info.partial && info.bytes == PAYLOAD + 10 && stats().partial == 1);
    at = 0;
    CHECK(begin(3) && append(3, &at, PAYLOAD + 10, 120));
    mount();
    CHECK(!info_of(1).partial && info_of(2).partial && info_of(3).partial && stats().partial == 2);

    /* The flash fails in the last sector, or memory for the sectors that wait runs out. */
    fresh(8);
    s_bad_write = 1;
    at = 0;
    CHECK(begin(4) && append(4, &at, PAYLOAD + 10, 120) && muse_note_store_finish(true, &info));
    CHECK(info.partial && info.bytes == PAYLOAD);
    fresh(4);
    CHECK(record(5, 2 * PAYLOAD));
    at = 0;
    CHECK(begin(6) && append(6, &at, 3 * PAYLOAD + 10, 120));
    s_no_memory = true;
    CHECK(!append(6, &at, 4 * PAYLOAD + 10, 120) && muse_note_store_finish(true, &info));
    s_no_memory = false;
    CHECK(info.partial && info.bytes == 3 * PAYLOAD);
    KEPT("6");
}

/* One that fills the whole flash takes every other note, but never its own start. */
static void test_too_long(void)
{
    fresh(4);
    CHECK(record(1, 100) && record(2, 100));
    volatile uint32_t at = 0;
    CHECK(begin(3) && !append(3, &at, 9 * PAYLOAD, 100));
    uint8_t byte = 0;
    CHECK(!muse_note_store_append(&byte, 1, 1));   /* and it stays failed */
    CHECK(muse_note_store_finish(true, NULL));
    CHECK(stats().replaced == 2 && stats().notes == 1 && stats().ahead == 0);
    CHECK(info_of(3).bytes == 4 * PAYLOAD);
    KEPT("3");
    CHECK(record(4, 4 * PAYLOAD));   /* exactly all of it */
    KEPT("4");
}

static void test_garbage(void)
{
    for (uint32_t seed = 1; seed <= 40; seed++) {
        fresh(8);
        s_rand = seed;
        CHECK(record(1, 3 * PAYLOAD));
        uint8_t header[64];
        memcpy(header, s_mem, sizeof(header));
        for (uint32_t i = 0; i < 8 * MUSE_NOTE_SECTOR; i++) {   /* another firmware's app was here */
            s_mem[i] = (uint8_t)rnd(256);
        }
        if (seed % 2) {   /* and something that looks like a header, but for a bit */
            header[rnd(52)] ^= (uint8_t)(1 << rnd(8));
            memcpy(s_mem + 5 * MUSE_NOTE_SECTOR, header, sizeof(header));
        }
        mount();
        KEPT("");
        for (uint32_t n = 1; n <= 9; n++) {
            CHECK(record(n, PAYLOAD + 1));
        }
        KEPT("6 7 8 9");
    }
}

static void test_bad_flash(void)
{
    /* Can't be read at all. */
    fresh(6);
    CHECK(record(1, 100));
    s_bad_read = 3;
    CHECK(!muse_note_store_mount(&s_flash));
    CHECK(!begin(2) && stats().notes == 0);
    /* Fails later on: no half-right answer. */
    s_bad_read = -1;
    mount();
    CHECK(record(2, 2 * PAYLOAD));
    s_bad_read = 2;
    static uint8_t buf[2 * PAYLOAD];
    CHECK(muse_note_store_read(info_of(2).seq, 0, buf, sizeof(buf)) == 0);

    for (int erase = 0; erase < 2; erase++) {
        fresh(6);
        *(erase ? &s_bad_erase : &s_bad_write) = 2;
        /* The note ends before the sector that fails. */
        volatile uint32_t at = 0;
        CHECK(begin(1) && !append(1, &at, 4 * PAYLOAD, 100) && muse_note_store_finish(true, NULL));
        CHECK(info_of(1).bytes == 2 * PAYLOAD);
        KEPT("1");
        /* After a restart that sector is next again. It costs one note, not every note. */
        CHECK(!record(2, 100) && record(3, 100));
        KEPT("1 3");
        /* Not even the last sector. */
        *(erase ? &s_bad_erase : &s_bad_write) = 4;
        at = 0;
        CHECK(begin(4) && append(4, &at, 200, 100) && !muse_note_store_finish(true, NULL));
        KEPT("1 3");
    }

    /* A note that can't be marked as deleted is erased. */
    fresh(6);
    CHECK(record(1, 100) && record(2, 100) && record(3, 100));
    s_bad_write = 0;
    CHECK(muse_note_store_delete(info_of(1).seq));
    KEPT("2 3");
    /* If that fails too, the caller knows, and can try again. */
    s_bad_write = s_bad_erase = 1;
    CHECK(!muse_note_store_delete(info_of(2).seq));
    CHECK(strcmp(kept(), "2 3") == 0 && info_of(2).state == MUSE_NOTE_DELIVERED);
    s_bad_write = s_bad_erase = -1;
    CHECK(muse_note_store_delete(info_of(2).seq));
    KEPT("3");
    /* A flash that says it wrote the mark, but didn't. */
    s_deaf = true;
    CHECK(!muse_note_store_delete(info_of(3).seq) && info_of(3).state == MUSE_NOTE_DELIVERED);
    s_deaf = false;
    mount();
    KEPT("3");
    /* The same for a cancelled note that is partly in flash. */
    volatile uint32_t at = 0;
    CHECK(begin(4) && append(4, &at, PAYLOAD + 10, 120));
    s_deaf = true;
    muse_note_store_cancel();
    CHECK(!muse_note_store_delete(info_of(4).seq) && info_of(4).state == MUSE_NOTE_CANCELLED);
    s_deaf = false;
    CHECK(muse_note_store_delete(info_of(4).seq));
    KEPT("3");
}

int main(int argc, char **argv)
{
    const char *test = argc > 1 ? argv[1] : "";
    uint32_t seed = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 1;
    snprintf(s_where, sizeof(s_where), "%s", test);
    static const struct {
        const char *name;
        void (*run)(void);
    } tests[] = {
        { "ring", test_ring },
        { "out_of_order_delete", test_out_of_order_delete },
        { "sequence", test_sequence },
        { "wear", test_wear },
        { "edges", test_edges },
        { "interrupted", test_interrupted },
        { "too_long", test_too_long },
        { "cancel_when_full", test_cancel_when_full },
        { "partial", test_partial },
        { "garbage", test_garbage },
        { "bad_flash", test_bad_flash },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (strcmp(test, tests[i].name) == 0) {
            tests[i].run();
            return 0;
        }
    }
    if (strcmp(test, "power_cuts") == 0) {
        test_power_cuts(seed);
    } else if (strcmp(test, "soak") == 0) {
        test_soak(seed);
    } else {
        fprintf(stderr, "no test \"%s\"\n", test);
        return 2;
    }
    return 0;
}
