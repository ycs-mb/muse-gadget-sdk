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

#include "muse_reply_ui.h"

#include <string.h>

#include "esp_heap_caps.h"

#include "muse_chat.h"
#include "muse_mem.h"
#include "muse_settings.h"
#include "muse_text.h"

#define TEXT_CAP MUSE_HATCH_TURN_TEXT_MAX
#define FETCH_MS 250           /* text streams in by the word: lay it out this often */
#define READ_CHARS_PER_S 15.0f /* about the pace of Muse's speech */
#define HOLD_S 6.0f            /* how long the last lines stay up */
#define TAP_MAX_MS 1500        /* as the lock's: longer is a resting thumb */
#define TAP_MAX_MOVE 30
#define TOP 24                 /* under the status line */
#define CAPTION_GAP 2
#define LINE_SPACE 3
#define PAD_HOR 12
#define PAD_VER LINE_SPACE     /* more would show a sliver of the next line */

#define COLOR_BACK 0x14161e
#define COLOR_TEXT 0xf2efff
#define COLOR_ACCENT 0xa77dff

static lv_obj_t *s_face, *s_panel, *s_text_lbl, *s_pause_icon;
static int s_bottom;
static char *s_text;         /* TEXT_CAP, in PSRAM: what the label shows */
static int s_len;
static uint32_t s_version;   /* of the reply text last seen */
static bool s_old;           /* a newer turn has begun, with no reply yet */
static bool s_up, s_paused;
static float s_read;         /* characters read so far, at reading pace */
static float s_held;         /* seconds since the last of it was read */
static uint32_t s_last_ms, s_fetched_ms;
static bool s_pressed;       /* a press that began on the panel */
static lv_point_t s_press_at;
static uint32_t s_press_ms;
static lv_indev_t *s_indev;

static void show_paused(bool paused)
{
    s_paused = paused;
    lv_obj_set_flag(s_pause_icon, LV_OBJ_FLAG_HIDDEN, !paused);
}

void muse_reply_ui_build(lv_obj_t *face, int bottom)
{
    if (!s_text) {
        s_text = heap_caps_malloc(TEXT_CAP, MUSE_BIG_CAPS);
    }
    s_face = face;
    s_bottom = bottom;
    s_pressed = false;

    s_panel = lv_obj_create(face);
    lv_obj_remove_style_all(s_panel);
    lv_obj_set_width(s_panel, lv_pct(100));
    lv_obj_set_style_bg_color(s_panel, lv_color_hex(COLOR_BACK), 0);
    lv_obj_set_style_bg_opa(s_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(s_panel, PAD_HOR, 0);
    lv_obj_set_style_pad_ver(s_panel, PAD_VER, 0);
    /* Up and down only, so a sideways swipe still turns the page. */
    lv_obj_set_scroll_dir(s_panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_panel, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(s_panel, LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC);

    s_text_lbl = lv_label_create(s_panel);
    lv_obj_set_width(s_text_lbl, lv_pct(100));
    lv_obj_set_style_text_font(s_text_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_line_space(s_text_lbl, LINE_SPACE, 0);
    lv_obj_set_style_text_color(s_text_lbl, lv_color_hex(COLOR_TEXT), 0);
    lv_label_set_text(s_text_lbl, s_up ? s_text : "");

    s_pause_icon = lv_label_create(s_panel);
    lv_obj_add_flag(s_pause_icon, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_style_text_font(s_pause_icon, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_pause_icon, lv_color_hex(COLOR_BACK), 0);
    lv_obj_set_style_bg_color(s_pause_icon, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_bg_opa(s_pause_icon, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_pause_icon, 6, 0);
    lv_obj_set_style_pad_hor(s_pause_icon, 8, 0);
    lv_obj_set_style_pad_ver(s_pause_icon, 3, 0);
    lv_label_set_text(s_pause_icon, LV_SYMBOL_PAUSE);
    lv_obj_align(s_pause_icon, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    show_paused(s_paused);

    lv_obj_set_flag(s_panel, LV_OBJ_FLAG_HIDDEN, !s_up);
}

static void hide(void)
{
    if (!s_up) {
        return;
    }
    s_up = s_pressed = false;
    s_read = s_held = 0;
    show_paused(false);
    lv_obj_add_flag(s_panel, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(s_text_lbl, "");
}

/* Picks up new reply text: more of this one, or another one. */
static void fetch(void)
{
    if (lv_tick_elaps(s_fetched_ms) < FETCH_MS) {
        return;
    }
    s_fetched_ms = lv_tick_get();
    int len = -1;
#if CONFIG_MUSE_HATCH   /* without it replies are only captions */
    len = muse_hatch_turn_text(s_text, TEXT_CAP, &s_version);
#endif
    if (len < 0) {
        return;
    }
    if (!len) {
        s_old = true;   /* a saved note going out, say: this one can still be finished */
        return;
    }
    muse_text_to_ascii(s_text, TEXT_CAP);
    s_len = strlen(s_text);
    const char *was = lv_label_get_text(s_text_lbl);
    /* Keeps the reader's place if there's more of it, or only its end was trimmed. */
    if (s_old || strncmp(s_text, was, LV_MIN(strlen(s_text), strlen(was))) != 0) {
        s_read = 0;
        show_paused(false);
    }
    lv_label_set_text(s_text_lbl, s_text);
    s_held = 0;
    s_old = false;
    s_up = s_len > 0;   /* not if it's all emoji, which the font lacks */
    lv_obj_set_flag(s_panel, LV_OBJ_FLAG_HIDDEN, !s_up);
}

/* Where the panel goes; cheap when nothing has changed. */
static void place(bool caption)
{
    bool upright = lv_obj_get_height(s_face) > lv_obj_get_width(s_face);
    int pitch = lv_font_get_line_height(&lv_font_montserrat_14) + LINE_SPACE;
    /* The caption band's height (muse_ui.c): two small lines, or four upright. */
    int top = TOP + (caption ? (upright ? 42 : 22) + CAPTION_GAP : 0);
    int lines = upright ? 5 : 3;
    int h = s_bottom - top;
    if (muse_settings_speaker_on()) {
        h = LV_MIN(h, lines * pitch - LINE_SPACE + 2 * PAD_VER);
    }
    lv_obj_set_pos(s_panel, 0, top);
    lv_obj_set_height(s_panel, h);
}

/* Moves the text so that what's being read is in the middle; true once it's all been read. */
static bool scroll(float dt)
{
    float total = (float)s_len;
    lv_obj_update_layout(s_panel);
    float text_h = (float)lv_obj_get_height(s_text_lbl);
    float view_h = (float)lv_obj_get_content_height(s_panel);
    if (s_pressed) {
        if (lv_indev_get_scroll_obj(s_indev) == s_panel) {
            s_read = (lv_obj_get_scroll_y(s_panel) + view_h / 2) * total / text_h;   /* carry on from there */
        }
        return false;
    }
    if (!s_paused) {
        s_read = LV_MIN(s_read + dt * READ_CHARS_PER_S, total);
    }
    float most = LV_MAX(text_h - view_h, 0);
    float y = LV_CLAMP(0, s_read / total * text_h - view_h / 2, most);
    if ((int)y != lv_obj_get_scroll_y(s_panel)) {
        lv_obj_scroll_to_y(s_panel, (int)y, LV_ANIM_OFF);
    }
    return !s_paused && s_read >= total;
}

bool muse_reply_ui_tick(muse_mode_t mode, bool caption)
{
    if (!s_text) {
        return false;
    }
    float dt = LV_MIN(lv_tick_elaps(s_last_ms), 100) / 1000.0f;   /* no leap after a page or sleep */
    s_last_ms = lv_tick_get();
    fetch();
    if (mode == MUSE_MODE_LISTENING) {
        hide();
    }
    if (!s_up) {
        return false;
    }
    bool replying = !s_old && (mode == MUSE_MODE_THINKING || mode == MUSE_MODE_SPEAKING);
    place(caption && !replying);
    bool read = scroll(dt);
    if (!s_paused && !s_pressed) {
        muse_state_poke();   /* no going dark halfway; paused or held, the usual time applies */
    }
    s_held = read && !replying ? s_held + dt : 0;
    if (s_held > HOLD_S) {
        hide();
    }
    return replying;
}

bool muse_reply_ui_touch(lv_event_code_t code, lv_indev_t *indev)
{
    if (!s_panel) {
        return false;
    }
    s_indev = indev;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    if (code == LV_EVENT_PRESSED) {
        lv_area_t a;
        lv_obj_get_coords(s_panel, &a);
        s_pressed = s_up && !muse_state_asleep() && p.x >= a.x1 && p.x <= a.x2 && p.y >= a.y1 && p.y <= a.y2;
        s_press_at = p;
        s_press_ms = lv_tick_get();
        return false;
    }
    bool tap = s_pressed && code == LV_EVENT_RELEASED && !lv_indev_get_scroll_obj(indev)
               && lv_tick_elaps(s_press_ms) < TAP_MAX_MS
               && LV_ABS(p.x - s_press_at.x) + LV_ABS(p.y - s_press_at.y) <= TAP_MAX_MOVE;
    s_pressed = false;
    if (tap) {
        show_paused(!s_paused);
    }
    return tap;
}

bool muse_reply_ui_pressed(void)
{
    return s_pressed;
}
