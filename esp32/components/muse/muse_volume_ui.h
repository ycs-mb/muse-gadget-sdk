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

/*
 * CGOTCHI-20: the volume, shown for a moment when a volume key is pressed. It
 * only shows it: the keys set it. On LVGL's top layer, so it's over whichever
 * page is up. Both functions run in the LVGL task.
 */

/* Call again after the screen has turned. */
void muse_volume_ui_build(void);
/* Each frame. */
void muse_volume_ui_tick(void);
