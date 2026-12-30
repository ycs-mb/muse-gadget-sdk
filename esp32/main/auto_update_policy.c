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

#include "auto_update_policy.h"

#include <string.h>

#define MAX_PART 999999u    // six digits, as parse() takes

void au_reset(au_record_t *rec)
{
    memset(rec, 0, sizeof(*rec));
    rec->format = AU_FORMAT;
}

bool au_valid(const au_record_t *rec)
{
    for (int i = 0; i < 3; i++) {
        if (rec->tried[i] > MAX_PART) return false;     // would hold every release back
    }
    return rec->format == AU_FORMAT && rec->tries <= AU_MAX_TRIES && rec->unreached <= AU_MAX_TRIES;
}

// Exactly three numbers of up to six digits, as release tags have.
static bool parse(const char *s, uint32_t out[3])
{
    for (int i = 0; i < 3; i++) {
        int digits = 0;
        out[i] = 0;
        while (*s >= '0' && *s <= '9') {
            if (++digits > 6) return false;
            out[i] = out[i] * 10 + (uint32_t)(*s++ - '0');
        }
        if (!digits || *s++ != (i < 2 ? '.' : '\0')) return false;
    }
    return true;
}

static int compare(const uint32_t a[3], const uint32_t b[3])
{
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    }
    return 0;
}

// An unknown level may be a nearly empty battery.
static bool powered(const au_inputs_t *in)
{
    return in->usb || in->battery_pct > 50;
}

bool au_may_restart(const au_inputs_t *in)
{
    return in->idle && !in->ble && powered(in);
}

bool au_tick(const au_record_t *rec, au_runtime_t *rt, const au_inputs_t *in, uint32_t dt_s)
{
    rt->uptime_s += dt_s;
    uint32_t period = rec->unreached >= AU_MAX_TRIES ? AU_UNREACHED_S : AU_PERIOD_S;
    if (rt->checked && rt->uptime_s - rt->last_check_s < period) return false;
    if (rt->uptime_s < AU_SETTLE_S || !in->muse || !au_may_restart(in)) return false;
    rt->checked = true;
    rt->last_check_s = rt->uptime_s;
    return true;
}

bool au_accept(au_record_t *rec, const char *version)
{
    uint32_t v[3];
    if (!parse(version, v)) return false;
    // Lower than one already tried, it is a release that was replaced. Taking it
    // would also forget the tries of the other.
    int order = compare(v, rec->tried);
    if (order < 0 || (order == 0 && rec->tries >= AU_MAX_TRIES)) return false;
    if (order > 0) {
        memcpy(rec->tried, v, sizeof(v));
        rec->tries = 0;
    }
    rec->tries++;
    return true;
}

bool au_checked(au_record_t *rec, bool reached)
{
    uint32_t was = rec->unreached;
    if (reached) {
        rec->unreached = 0;
    } else if (rec->unreached < AU_MAX_TRIES) {
        rec->unreached++;
    }
    return rec->unreached != was;
}
