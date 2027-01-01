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
 * What the home screen adds in dictaphone mode (DICTAPHONE.md): that it's the
 * dictaphone, the notes waiting, how the last one went and how full the storage
 * is. In Ask Muse mode it only names the mode, and says when a note has
 * arrived or the waiting ones can't be delivered. LVGL's task only.
 */

/* Builds it on the home tile; called again after each turn of the picture, the old widgets gone. */
void muse_notes_ui_build(lv_obj_t *home, int w, int h);
/* Every frame with the home tile in view. */
void muse_notes_ui_tick(muse_mode_t mode, float now);
