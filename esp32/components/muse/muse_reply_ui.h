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

#include "lvgl.h"

#include "muse_state.h"

/*
 * CGOTCHI-20: Muse's reply in full, over the face, whether or not it's spoken
 * too (muse_settings_speaker_on). Spoken, a few lines at the top, clear of the
 * eyes and mouth; otherwise a page. Text longer than that scrolls by itself at
 * reading pace; a tap pauses it and another carries on, and a finger can drag
 * it. It goes a few seconds after the last line, or when a recording starts.
 * All of these run in the LVGL task.
 */

/* On `face`, down to `bottom` px from its top. Call again after the screen has
 * turned: a reply that was showing carries on where it was. */
void muse_reply_ui_build(lv_obj_t *face, int bottom);

/* Each frame the face is showing. `caption`: there's one to keep clear of.
 * Returns true while it would only repeat what's shown here. */
bool muse_reply_ui_tick(muse_mode_t mode, bool caption);

/* First look at a touch, by indev event: true if it was a tap on the reply, now dealt with.
 * LV_EVENT_PRESS_LOST for a touch that something over the reply takes. */
bool muse_reply_ui_touch(lv_event_code_t code, lv_indev_t *indev);

/* Whether the finger that's down went down on the reply: then it isn't holding to talk. */
bool muse_reply_ui_pressed(void);
