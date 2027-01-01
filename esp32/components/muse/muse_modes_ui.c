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

#include "muse_modes_ui.h"

#include <string.h>

#include "muse_settings.h"

/* As muse_settings_ui.c draws a short screen. */
#define MARGIN 8
#define GAP 8
#define TITLE_Y 16
#define TOP 40
#define CHOICE_H 64
#define ROW_H 46
#define RADIUS 12

#define COLOR_TEXT 0xf2efff
#define COLOR_DIM 0x8b84a8
#define COLOR_CARD 0x1a1530
#define COLOR_CARD_PRESSED 0x2e2552
#define COLOR_ACCENT 0xa77dff      /* a mode's colour on the home screen too */
#define COLOR_ASK 0x5cb8ff
#define COLOR_ON_CHOSEN 0x14161e
#define COLOR_SWITCH_OFF 0x3a3358
#define COLOR_WARN 0xffb45c

typedef struct {
    lv_obj_t *card, *icon, *name;
} choice_t;

static choice_t s_dictaphone, s_ask;
static lv_obj_t *s_listen;
static lv_obj_t *s_note;
static int s_shown_mode = -1;   /* -1: nothing shown yet */

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *card(lv_obj_t *tile, int x, int y, int w, int h, bool clickable)
{
    lv_obj_t *c = clickable ? lv_button_create(tile) : lv_obj_create(tile);
    lv_obj_remove_style_all(c);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_set_style_radius(c, RADIUS, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(COLOR_CARD), 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

static void show_choice(const choice_t *c, bool chosen, uint32_t color)
{
    lv_obj_set_style_bg_color(c->card, lv_color_hex(chosen ? color : COLOR_CARD), 0);
    lv_obj_set_style_bg_color(c->card, lv_color_hex(chosen ? color : COLOR_CARD_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(c->icon, lv_color_hex(chosen ? COLOR_ON_CHOSEN : color), 0);
    lv_obj_set_style_text_color(c->name, lv_color_hex(chosen ? COLOR_ON_CHOSEN : COLOR_TEXT), 0);
}

static void on_choice(lv_event_t *e)
{
    muse_settings_set_dictaphone(lv_event_get_user_data(e) == &s_dictaphone);
    muse_modes_ui_tick();
}

static void on_listen(lv_event_t *e)
{
    (void)e;
    muse_settings_set_speaker_on(lv_obj_has_state(s_listen, LV_STATE_CHECKED));
}

static void build_choice(choice_t *c, lv_obj_t *tile, int x, int w, const char *icon, const char *name)
{
    c->card = card(tile, x, TOP, w, CHOICE_H, true);
    lv_obj_set_flex_flow(c->card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c->card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(c->card, 4, 0);
    c->icon = label(c->card, &lv_font_montserrat_20, COLOR_ACCENT, icon);
    c->name = label(c->card, &lv_font_montserrat_16, COLOR_TEXT, name);
    lv_obj_add_event_cb(c->card, on_choice, LV_EVENT_CLICKED, c);
}

void muse_modes_ui_build(lv_obj_t *tile, int w, int h)
{
    s_shown_mode = -1;

    lv_obj_t *title = label(tile, &lv_font_unscii_16, COLOR_ACCENT, "MODE");
    lv_obj_set_style_text_letter_space(title, 2, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, TITLE_Y);

    int inner = w - 2 * MARGIN;
    int half = (inner - GAP) / 2;
    build_choice(&s_dictaphone, tile, MARGIN, half, LV_SYMBOL_EDIT, "Dictaphone");
    build_choice(&s_ask, tile, MARGIN + half + GAP, half, LV_SYMBOL_HOME, "Ask Muse");

    int y = TOP + CHOICE_H + GAP;
    lv_obj_t *row = card(tile, MARGIN, y, inner, ROW_H, false);
    lv_obj_t *name = label(row, &lv_font_montserrat_20, COLOR_TEXT, "Listen reply");
    lv_obj_align(name, LV_ALIGN_LEFT_MID, 16, 0);
    s_listen = lv_switch_create(row);
    lv_obj_set_size(s_listen, 60, 32);
    lv_obj_align(s_listen, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_ext_click_area(s_listen, 10);
    lv_obj_set_style_bg_color(s_listen, lv_color_hex(COLOR_SWITCH_OFF), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_listen, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(s_listen, on_listen, LV_EVENT_VALUE_CHANGED, NULL);

    /* Down to the page dots. */
    y += ROW_H + GAP;
    s_note = label(tile, &lv_font_montserrat_16, COLOR_DIM, "");
    lv_obj_set_pos(s_note, MARGIN + 8, y);
    lv_obj_set_size(s_note, inner - 16, h - y - 20);
    lv_label_set_long_mode(s_note, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(s_note, LV_TEXT_ALIGN_CENTER, 0);

    muse_modes_ui_tick();   /* fill it in now, not at the next tick */
}

void muse_modes_ui_tick(void)
{
    bool dictaphone = muse_settings_dictaphone();
    if (s_shown_mode != (int)dictaphone) {
        s_shown_mode = dictaphone;
        show_choice(&s_dictaphone, dictaphone, COLOR_ACCENT);
        show_choice(&s_ask, !dictaphone, COLOR_ASK);
    }

    bool listen = muse_settings_speaker_on();
    if (listen != lv_obj_has_state(s_listen, LV_STATE_CHECKED)) {
        lv_obj_set_state(s_listen, LV_STATE_CHECKED, listen);
    }

    bool set_up = muse_settings_notes_set_up();
    const char *text = !dictaphone ? "What you say goes to Muse, who answers."
                       : set_up    ? "Notes are kept here and sent to your Mac."
                                   : "Notes are kept here: no Mac is set up to send them to.";
    if (strcmp(text, lv_label_get_text(s_note)) != 0) {
        lv_label_set_text(s_note, text);
        lv_obj_set_style_text_color(s_note, lv_color_hex(dictaphone && !set_up ? COLOR_WARN : COLOR_DIM), 0);
    }
}
