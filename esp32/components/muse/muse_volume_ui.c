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

#include "muse_volume_ui.h"

#include "lvgl.h"

#include "muse_settings.h"
#include "muse_state.h"

#define SHOWN_S 1.6f
#define PILL_W 184
#define PILL_H 34

#define COLOR_BACK 0x1a1530
#define COLOR_ACCENT 0xa77dff
#define COLOR_TRACK 0x3a3358
#define COLOR_TEXT 0xf2efff

static lv_obj_t *s_pill, *s_icon, *s_bar, *s_pct;

static lv_obj_t *label(const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(s_pill);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(COLOR_TEXT), 0);
    lv_label_set_text(l, "");
    return l;
}

void muse_volume_ui_build(void)
{
    if (s_pill) {
        lv_obj_delete(s_pill);
    }
    s_pill = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_pill);
    lv_obj_set_size(s_pill, PILL_W, PILL_H);
    lv_obj_align(s_pill, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_set_style_radius(s_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_pill, lv_color_hex(COLOR_BACK), 0);
    lv_obj_set_style_bg_opa(s_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_pill, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_set_style_border_width(s_pill, 1, 0);
    lv_obj_remove_flag(s_pill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_pill, LV_OBJ_FLAG_HIDDEN);

    s_icon = label(&lv_font_montserrat_20);
    lv_obj_align(s_icon, LV_ALIGN_LEFT_MID, 14, 0);
    s_bar = lv_bar_create(s_pill);
    lv_obj_set_size(s_bar, 72, 8);
    lv_obj_align(s_bar, LV_ALIGN_LEFT_MID, 54, 0);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(COLOR_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(COLOR_ACCENT), LV_PART_INDICATOR);
    s_pct = label(&lv_font_montserrat_14);
    lv_obj_align(s_pct, LV_ALIGN_RIGHT_MID, -14, 0);
}

void muse_volume_ui_tick(void)
{
    bool show = muse_state_volume_key_secs() < SHOWN_S;
    if (show) {
        /* Muted with Listen reply off too: nothing is played, however loud. */
        int v = muse_settings_volume();
        const char *icon = !v || !muse_settings_speaker_on() ? LV_SYMBOL_MUTE LV_SYMBOL_CLOSE
                           : v < 50                          ? LV_SYMBOL_VOLUME_MID
                                                             : LV_SYMBOL_VOLUME_MAX;
        static int shown = -1;
        static const char *shown_icon;
        bool up = !lv_obj_has_flag(s_pill, LV_OBJ_FLAG_HIDDEN);
        if (!up || v != shown || icon != shown_icon) {
            lv_label_set_text(s_icon, icon);
            lv_bar_set_value(s_bar, v, LV_ANIM_OFF);
            lv_label_set_text_fmt(s_pct, "%d%%", v);
            shown = v;
            shown_icon = icon;
        }
    }
    if (show == lv_obj_has_flag(s_pill, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_flag(s_pill, LV_OBJ_FLAG_HIDDEN, !show);
    }
}
