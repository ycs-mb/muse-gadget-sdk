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

#include "lvgl.h"

/*
 * The second screen, between home and settings: what the talk controls do
 * (Dictaphone or Ask Muse) and whether Muse's replies are spoken. LVGL's task
 * only.
 */

/* Builds it on its tile; called again after each turn of the picture, the old widgets gone. */
void muse_modes_ui_build(lv_obj_t *tile, int w, int h);
/* A few times a second: shows settings changed elsewhere. */
void muse_modes_ui_tick(void);
