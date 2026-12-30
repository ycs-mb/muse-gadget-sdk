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

typedef enum {
    OTA_RESULT_APPLIED,   // written + verified; device will reboot shortly
    OTA_RESULT_SKIPPED,   // OTA disabled or incoming image not newer; not installed
    OTA_RESULT_FAILED,    // download / verification / flash error
} ota_result_t;

typedef struct {
    ota_result_t result;
    const char *detail;          // short human-readable reason / error
    const char *new_version;     // incoming image version (NULL if unknown)
    const char *running_version; // currently running image version
} ota_event_t;

// Reports the outcome of an OTA attempt. May run synchronously when disabled or
// unable to start, otherwise on the OTA task before reboot on success.
// `user` is the pointer passed to ota_start (caller-owned).
typedef void (*ota_status_cb)(const ota_event_t *ev, void *user);

// Whether this build accepts OTA updates (CONFIG_HOMEHUB_OTA_ENABLED).
bool ota_is_enabled(void);

// Download a firmware image from `url` (HTTPS) with the streaming esp_https_ota
// API. The incoming image's embedded descriptor is read first: unless `force`
// is set, the install is skipped when the image's version is not newer than the
// running one. An older version is skipped even with `force`. On success the
// image is verified (SHA-256 + signature, when signing is enabled) and the
// device reboots. Runs on its own task; returns immediately. `cb` may be NULL.
// When disabled, synchronously reports SKIPPED without starting a download or
// task; force cannot override this setting.
void ota_start(const char *url, bool force, ota_status_cb cb, void *user);

// For automatic updates (CGOTCHI-18). As ota_start() without `force`, but:
// - a newer version must have a higher number, not just another suffix;
// - `accept` is asked before downloading it, and false skips it;
// - OTA_RESULT_APPLIED leaves the restart to the caller (ota_restart()).
// `accept` is required, and both callbacks get `user`.
void ota_start_automatic(const char *url, bool (*accept)(const char *version, void *user),
                         ota_status_cb cb, void *user);

// Whether an update is running, whoever started it.
bool ota_is_busy(void);

// Restarts into an installed release. Returns if an update is running instead,
// which it would cut off.
void ota_restart(void);
