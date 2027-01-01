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

#include "muse_notes_ui.h"

#include <stdio.h>
#include <string.h>

#include "muse_notes.h"
#include "muse_settings.h"

/*
 * All of it keeps off Sheldon's eyes, nose and mouth. Landscape has room
 * beside him: the notes waiting on the left, the storage on the right, the
 * status line under his chin and warnings over his hair. Upright there's none,
 * so one card over his hair holds the lot.
 */

#define TICK_S 0.25f
#define DELIVERED_S 4.0f
#define REPLACED_S 8.0f
#define STORAGE_WARN_PCT 80

#define COLOR_TEXT 0xf2efff
#define COLOR_DIM 0xb9b3d6         /* lighter than elsewhere: small type on grey */
#define COLOR_ACCENT 0xa77dff      /* as the modes screen has them */
#define COLOR_ASK 0x5cb8ff
#define COLOR_OK 0x6ff0bf
#define COLOR_WARN 0xffb45c
#define COLOR_DANGER 0xff5c5c
#define COLOR_BAND 0x14161e        /* the lock and mic icons' discs */
#define COLOR_TRACK 0x4a4660

#define CAPTION_BOTTOM 46          /* landscape: two lines, then ours */
#define CARD_TOP 68                /* upright: under its four lines */
#define SIDE_W 64                  /* beside the face: eight small characters */
#define BAR_H 6

/* What's on screen; the widgets are only touched when it changes. */
typedef struct {
    bool dictaphone;
    bool details;          /* not while recording or answering: only the mode then */
    bool line;             /* the status line; in Ask Muse mode only for a note that arrived, or notes that can't */
    bool storage;
    bool tick;             /* a note has just arrived */
    int waiting;
    int used_pct;
    uint32_t status_color, warning_color;
    char length[16];
    char status[24];
    char warning[32];
} view_t;

static view_t s_shown;
static bool s_shown_valid;
static float s_next_tick;
static muse_mode_t s_last_mode;
static bool s_last_dictaphone;
static uint32_t s_delivered, s_replaced;   /* counted since boot, so from 0 */
static float s_delivered_t = -DELIVERED_S, s_replaced_t = -REPLACED_S;

static bool s_upright;
static lv_obj_t *s_mode;
static lv_obj_t *s_card;                   /* upright: holds all of the below */
static lv_obj_t *s_notes;                  /* count, or tick, and length */
static lv_obj_t *s_count, *s_unit, *s_length;
static lv_obj_t *s_store, *s_pct, *s_track, *s_fill;
static lv_obj_t *s_status, *s_warning;

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "");
    return l;
}

/* A band behind small type, so it reads over the picture. */
static void band(lv_obj_t *o, uint32_t color, lv_opa_t opa)
{
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_set_style_radius(o, 6, 0);
    lv_obj_set_style_pad_hor(o, 6, 0);
    lv_obj_set_style_pad_ver(o, 4, 0);
}

/* A row or column of labels; touches go through to the face. */
static lv_obj_t *box(lv_obj_t *parent, lv_flex_flow_t flow, int w, int gap)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(b, w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(b, flow);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(b, gap, 0);
    return b;
}

static void set_text(lv_obj_t *l, const char *text)
{
    if (strcmp(lv_label_get_text(l), text) != 0) {
        lv_label_set_text(l, text);
    }
}

static void set_color(lv_obj_t *l, uint32_t color)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(l, LV_PART_MAIN), lv_color_hex(color))) {
        lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    }
}

static void set_visible(lv_obj_t *o, bool visible)
{
    if (visible == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_flag(o, LV_OBJ_FLAG_HIDDEN, !visible);
    }
}

static lv_obj_t *build_bar(lv_obj_t *parent, int w)
{
    s_track = lv_obj_create(parent);
    lv_obj_remove_style_all(s_track);
    lv_obj_remove_flag(s_track, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_track, w, BAR_H);
    lv_obj_set_style_radius(s_track, BAR_H / 2, 0);
    lv_obj_set_style_bg_opa(s_track, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_track, lv_color_hex(COLOR_TRACK), 0);
    s_fill = lv_obj_create(s_track);
    lv_obj_remove_style_all(s_fill);
    lv_obj_remove_flag(s_fill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_fill, 0, BAR_H);
    lv_obj_set_style_radius(s_fill, BAR_H / 2, 0);
    lv_obj_set_style_bg_opa(s_fill, LV_OPA_COVER, 0);
    return s_track;
}

static void build_landscape(lv_obj_t *home, int w)
{
    const lv_font_t *small = &lv_font_unscii_8;

    /* Between the middle key's icon and Vol+'s. */
    lv_obj_align(s_mode, LV_ALIGN_TOP_MID, 64, 2);

    s_notes = box(home, LV_FLEX_FLOW_COLUMN, SIDE_W, 4);
    lv_obj_align(s_notes, LV_ALIGN_TOP_LEFT, 8, 74);
    s_count = label(s_notes, &lv_font_montserrat_28, COLOR_TEXT);
    s_unit = label(s_notes, small, COLOR_TEXT);
    s_length = label(s_notes, small, COLOR_DIM);

    s_store = box(home, LV_FLEX_FLOW_COLUMN, SIDE_W, 6);
    lv_obj_align(s_store, LV_ALIGN_TOP_LEFT, w - 8 - SIDE_W, 82);
    s_pct = label(s_store, &lv_font_montserrat_20, COLOR_TEXT);
    build_bar(s_store, SIDE_W - 8);
    lv_label_set_text(label(s_store, small, COLOR_DIM), "STORAGE");

    s_status = label(home, small, COLOR_TEXT);
    band(s_status, COLOR_BAND, LV_OPA_80);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_MID, 0, -3);

    s_warning = label(home, small, COLOR_WARN);
    band(s_warning, COLOR_BAND, LV_OPA_80);
    lv_obj_align(s_warning, LV_ALIGN_TOP_MID, 0, CAPTION_BOTTOM + 3);
}

static void build_upright(lv_obj_t *home)
{
    const lv_font_t *small = &lv_font_unscii_8;

    lv_obj_align(s_mode, LV_ALIGN_TOP_MID, 0, CARD_TOP);

    s_card = box(home, LV_FLEX_FLOW_COLUMN, 160, 4);
    band(s_card, COLOR_BAND, LV_OPA_80);
    lv_obj_align(s_card, LV_ALIGN_TOP_MID, 0, CARD_TOP + 18);

    s_notes = box(s_card, LV_FLEX_FLOW_ROW, LV_SIZE_CONTENT, 6);
    s_count = label(s_notes, &lv_font_montserrat_14, COLOR_TEXT);
    s_unit = label(s_notes, small, COLOR_TEXT);
    s_length = label(s_notes, small, COLOR_DIM);

    s_status = label(s_card, small, COLOR_TEXT);
    s_warning = label(s_card, small, COLOR_WARN);
    lv_obj_set_width(s_warning, lv_pct(100));   /* it takes two lines */
    lv_obj_set_style_text_line_space(s_warning, 2, 0);

    s_store = box(s_card, LV_FLEX_FLOW_ROW, LV_SIZE_CONTENT, 6);
    build_bar(s_store, 104);
    s_pct = label(s_store, small, COLOR_DIM);
}

void muse_notes_ui_build(lv_obj_t *home, int w, int h)
{
    s_shown_valid = false;
    s_next_tick = 0;
    s_upright = h > w;
    s_card = NULL;

    s_mode = label(home, &lv_font_unscii_8, COLOR_BAND);
    band(s_mode, COLOR_ACCENT, LV_OPA_COVER);
    if (s_upright) {
        build_upright(home);
        lv_obj_add_flag(s_card, LV_OBJ_FLAG_HIDDEN);
    } else {
        build_landscape(home, w);
        lv_obj_add_flag(s_notes, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_store, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_status, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_warning, LV_OBJ_FLAG_HIDDEN);
    }
}

static void describe_status(const muse_notes_status_t *n, view_t *v)
{
    const char *text = "";
    v->status_color = COLOR_TEXT;
    if (!n->storage) {
        text = "NO PLACE FOR NOTES";
        v->status_color = COLOR_DANGER;
    } else if (v->tick) {
        text = "NOTE DELIVERED";
        v->status_color = COLOR_OK;
    } else if (!n->waiting) {
        text = n->delivered ? "ALL DELIVERED" : "READY TO RECORD";
    } else {
        switch (n->send) {
        case MUSE_NOTES_SENDING:
            snprintf(v->status, sizeof(v->status), "SENDING %d%%", n->send_pct);
            return;
        case MUSE_NOTES_NOT_SET:
            text = "SAVED, NO MAC SET";
            v->status_color = COLOR_WARN;
            break;
        case MUSE_NOTES_NO_WIFI:
            text = "WAITING FOR WI-FI";
            v->status_color = COLOR_WARN;
            break;
        case MUSE_NOTES_UNREACHABLE:
            text = "MAC UNREACHABLE";
            v->status_color = COLOR_WARN;
            break;
        case MUSE_NOTES_DENIED:
            text = "MAC REFUSED TOKEN";
            v->status_color = COLOR_DANGER;
            break;
        case MUSE_NOTES_REFUSED:
            text = "MAC REFUSED NOTE";
            v->status_color = COLOR_DANGER;
            break;
        case MUSE_NOTES_STUCK:
            text = "SENT, CAN'T DELETE";
            v->status_color = COLOR_DANGER;
            break;
        default:
            text = "NOTE SAVED";
            break;
        }
    }
    strlcpy(v->status, text, sizeof(v->status));
}

static void describe(muse_mode_t mode, float now, view_t *v)
{
    memset(v, 0, sizeof(*v));   /* compared as a whole, padding and all */
    v->dictaphone = muse_settings_dictaphone();
    if (mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING || mode == MUSE_MODE_SPEAKING) {
        return;   /* and what has changed is shown once there's room again */
    }
    muse_notes_status_t n;
    muse_notes_status(&n);
    if (n.delivered != s_delivered) {
        s_delivered = n.delivered;
        s_delivered_t = now;
    }
    if (n.replaced != s_replaced) {
        s_replaced = n.replaced;
        s_replaced_t = now;
    }
    v->storage = n.storage;
    v->tick = now - s_delivered_t < DELIVERED_S;
    v->details = v->dictaphone;
    describe_status(&n, v);
    v->line = v->details || v->tick || (n.waiting && v->status_color != COLOR_TEXT);
    if (!v->line) {
        v->status[0] = '\0';   /* or each percent sent would be a change to draw */
    }
    if (!v->details) {
        return;
    }
    v->waiting = n.waiting;
    v->used_pct = LV_CLAMP(0, n.used_pct, 100);
    unsigned secs = (unsigned)((n.waiting_ms + 500) / 1000);
    if (secs < 60) {
        snprintf(v->length, sizeof(v->length), "%u SEC", secs);
    } else {
        snprintf(v->length, sizeof(v->length), "%u MIN", (secs + 30) / 60);
    }
    if (now - s_replaced_t < REPLACED_S) {
        strlcpy(v->warning, "OLDEST NOTE WAS REPLACED", sizeof(v->warning));
        v->warning_color = COLOR_DANGER;
    } else if (n.storage && n.replaces_oldest) {
        strlcpy(v->warning, "FULL: OLDEST WILL BE REPLACED", sizeof(v->warning));
        v->warning_color = COLOR_WARN;
    } else if (n.partial) {
        strlcpy(v->warning, n.partial == 1 ? "A NOTE IS INCOMPLETE" : "SOME NOTES ARE INCOMPLETE", sizeof(v->warning));
        v->warning_color = COLOR_WARN;
    }
}

static void show(const view_t *v)
{
    uint32_t mode_color = v->dictaphone ? COLOR_ACCENT : COLOR_ASK;
    if (!s_shown_valid || v->dictaphone != s_shown.dictaphone) {
        set_text(s_mode, v->dictaphone ? "DICTAPHONE" : "ASK MUSE");
        lv_obj_set_style_bg_color(s_mode, lv_color_hex(mode_color), 0);
    }
    if (s_card) {
        set_visible(s_card, v->line);
    }
    set_visible(s_notes, v->details && v->storage && (v->waiting || v->tick));
    set_visible(s_store, v->details && v->storage);
    set_visible(s_status, v->line);
    set_visible(s_warning, v->warning[0]);
    if (v->line) {
        set_text(s_status, v->status);
        set_color(s_status, v->status_color);
    }
    if (!v->details) {
        return;
    }

    char buf[24];
    snprintf(buf, sizeof(buf), "%d", v->waiting);
    set_text(s_count, v->tick ? LV_SYMBOL_OK : buf);
    set_color(s_count, v->tick ? COLOR_OK : COLOR_TEXT);
    if (v->tick) {
        /* What's left moves under the tick. */
        snprintf(buf, sizeof(buf), "%d LEFT", v->waiting);
        set_text(s_unit, v->waiting ? buf : "SENT");
    } else {
        set_text(s_unit, v->waiting == 1 ? "NOTE" : "NOTES");
    }
    set_text(s_length, v->length);
    set_visible(s_length, v->waiting > 0);

    bool tight = v->used_pct >= STORAGE_WARN_PCT;
    snprintf(buf, sizeof(buf), "%d%%", v->used_pct);
    set_text(s_pct, buf);
    set_color(s_pct, tight ? COLOR_WARN : s_upright ? COLOR_DIM : COLOR_TEXT);
    if (!s_shown_valid || !s_shown.details || v->used_pct != s_shown.used_pct) {
        int track = lv_obj_get_style_width(s_track, LV_PART_MAIN);
        int w = track * v->used_pct / 100;
        lv_obj_set_width(s_fill, v->used_pct ? LV_MAX(w, BAR_H) : 0);
        lv_obj_set_style_bg_color(s_fill, lv_color_hex(tight ? COLOR_WARN : COLOR_ACCENT), 0);
    }

    if (v->warning[0]) {
        set_text(s_warning, v->warning);
        set_color(s_warning, v->warning_color);
    }
}

void muse_notes_ui_tick(muse_mode_t mode, float now)
{
    bool dictaphone = muse_settings_dictaphone();
    bool changed = !s_shown_valid || mode != s_last_mode || dictaphone != s_last_dictaphone;
    if (!changed && now < s_next_tick) {
        return;
    }
    s_next_tick = now + TICK_S;
    s_last_mode = mode;
    s_last_dictaphone = dictaphone;

    view_t v;
    describe(mode, now, &v);
    if (s_shown_valid && !memcmp(&v, &s_shown, sizeof(v))) {
        return;
    }
    show(&v);
    s_shown = v;
    s_shown_valid = true;
}
