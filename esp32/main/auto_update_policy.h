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
#include <stdint.h>

/*
 * The rules of automatic updates (CGOTCHI-18), with no hardware in them: when to
 * look for a newer release, when to install it and when to restart into it.
 * Going back after a bad release is not part of this. As after any update, the
 * bootloader goes back if the new one doesn't reach Muse (ota_verify_task() in
 * app.c); the tries below then keep it from being installed for ever.
 */

#define AU_SETTLE_S     120u
#define AU_PERIOD_S     3600u
#define AU_UNREACHED_S  (24u * 3600u)   // between checks once AU_MAX_TRIES reached no release
#define AU_MAX_TRIES    3
#define AU_FORMAT       1u              // of au_record_t: raise it when that changes

// Kept in flash, so checked with au_valid() when read back.
typedef struct {
    uint32_t format;
    uint32_t tried[3];      // the highest version downloaded by itself; 0.0.0: none
    uint32_t tries;         // downloads of it
    uint32_t unreached;     // checks in a row that got to no release
} au_record_t;

// For this boot only.
typedef struct {
    uint32_t uptime_s;
    uint32_t last_check_s;
    bool checked;
} au_runtime_t;

typedef struct {
    bool muse;          // connected to Muse. A release installed while it can't be
                        // reached would be taken back by the bootloader.
    bool idle;          // not talking or updating, out of Settings and the menu, untouched a while
    bool ble;           // phone setup Bluetooth is on: no memory for an update
    bool usb;           // a computer is on the USB port
    int battery_pct;    // -1: unknown
} au_inputs_t;

// An empty record: nothing tried yet.
void au_reset(au_record_t *rec);
// Whether a record read from flash can be used.
bool au_valid(const au_record_t *rec);

// Whether to look for a newer release now.
bool au_tick(const au_record_t *rec, au_runtime_t *rt, const au_inputs_t *in, uint32_t dt_s);
// Whether a check may download `version`, which must look like 999.1.0. Yes uses
// up one of its tries: save `rec` before downloading, so that a download that
// crashes the device counts too.
bool au_accept(au_record_t *rec, const char *version);
// How a check went: whether it got as far as a release's version. True if `rec`
// changed.
bool au_checked(au_record_t *rec, bool reached);
// Whether this is a good moment to restart into what was installed.
bool au_may_restart(const au_inputs_t *in);
