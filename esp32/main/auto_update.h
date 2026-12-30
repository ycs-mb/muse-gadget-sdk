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

#include "auto_update_policy.h"

/*
 * Automatic updates (CONFIG_HOMEHUB_OTA_AUTO): runs auto_update_policy.h on the
 * device, keeping its record in flash and installing through ota.h.
 */

typedef struct {
    // Both are called from other tasks.
    void (*inputs)(au_inputs_t *out);
    void (*busy)(bool busy);    // checking or downloading: keep Wi-Fi on
} auto_update_ops_t;

// Early in boot, after NVS is up: counts a crash before anything else can, and
// from here on keeps the bootloader from going back to the other app slot.
void auto_update_boot(void);
// Once the device can report its state. `ops` must stay valid.
void auto_update_start(const auto_update_ops_t *ops);
