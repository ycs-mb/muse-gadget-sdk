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

// SPIKE ONLY (CGOTCHI-24A): the decision of protocol v3's safe_to_restart(),
// apart from the firmware so a computer can test it.
#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    bool recording;      // a dictaphone note is being recorded
    bool saving;         // it has ended, and some of it may still be only in PSRAM
    bool held_audio;     // audio for Muse is only in RAM
    bool in_turn;        // listening, thinking or speaking
    bool updating;       // an update is downloading or waiting to restart
    bool unconfirmed;    // this firmware isn't confirmed: a restart would roll it back
    bool setup;          // not paired, or phone setup is on
} spike_state_t;

// NULL when a restart loses nothing, or else what it would lose.
static inline const char *spike_unsafe(const spike_state_t *s) {
    if (s->saving) return "saving";
    if (s->recording) return "recording";
    if (s->held_audio) return "ask-muse-held";
    if (s->in_turn) return "in-turn";
    if (s->updating) return "updating";
    if (s->unconfirmed) return "unconfirmed";
    if (s->setup) return "setup";
    return NULL;
}
