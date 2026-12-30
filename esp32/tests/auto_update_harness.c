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

// The rules of automatic updates: main/auto_update_policy.c.

#include "auto_update_policy.h"

#include <assert.h>
#include <stddef.h>
#include <string.h>

#define DT 10u

static const au_inputs_t GOOD = { .muse = true, .idle = true, .battery_pct = 80 };

// Ticks for `secs`; how many checks were asked for.
static int run(const au_record_t *rec, au_runtime_t *rt, const au_inputs_t *in, uint32_t secs)
{
    int checks = 0;
    for (uint32_t t = 0; t < secs; t += DT) checks += au_tick(rec, rt, in, DT);
    return checks;
}

static void test_schedule(void)
{
    au_record_t rec;
    au_runtime_t rt = { 0 };
    au_reset(&rec);
    assert(run(&rec, &rt, &GOOD, AU_SETTLE_S - DT) == 0);
    assert(run(&rec, &rt, &GOOD, DT) == 1);     // no day of waiting first
    assert(run(&rec, &rt, &GOOD, AU_PERIOD_S - DT) == 0);
    assert(run(&rec, &rt, &GOOD, DT) == 1);
    assert(run(&rec, &rt, &GOOD, 5 * AU_PERIOD_S) == 5);

    // After a bad moment, one check at the first good one.
    au_inputs_t in = GOOD;
    in.idle = false;
    assert(run(&rec, &rt, &in, 10 * AU_PERIOD_S) == 0);
    assert(run(&rec, &rt, &GOOD, 100) == 1);
}

static void test_guards(void)
{
    static const struct {
        au_inputs_t in;
        bool check, restart;
    } cases[] = {
        { { .muse = true, .idle = true, .battery_pct = 51 }, true, true },
        { { .muse = true, .idle = true, .battery_pct = 50 }, false, false },
        { { .muse = true, .idle = true, .battery_pct = -1 }, false, false },    // unknown
        { { .muse = true, .idle = true, .battery_pct = -1, .usb = true }, true, true },
        { { .muse = true, .idle = true, .battery_pct = 5, .usb = true }, true, true },
        { { .muse = true, .idle = true, .battery_pct = 80, .ble = true }, false, false },
        { { .muse = true, .battery_pct = 80, .usb = true }, false, false },
        { { .idle = true, .battery_pct = 80 }, false, true },   // Wi-Fi naps with the screen off
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        au_record_t rec;
        au_runtime_t rt = { 0 };
        au_reset(&rec);
        assert(run(&rec, &rt, &cases[i].in, AU_SETTLE_S) == cases[i].check);
        assert(au_may_restart(&cases[i].in) == cases[i].restart);
    }
}

static void test_tries(void)
{
    au_record_t rec;
    au_reset(&rec);
    for (int i = 0; i < AU_MAX_TRIES; i++) assert(au_accept(&rec, "999.2.0"));
    au_record_t before = rec;
    assert(!au_accept(&rec, "999.2.0"));

    // Another release in between doesn't give the first one new tries.
    assert(!au_accept(&rec, "999.1.9"));
    assert(!au_accept(&rec, "998.9.9"));
    assert(memcmp(&rec, &before, sizeof(rec)) == 0);
    assert(au_accept(&rec, "999.10.0"));        // a number, not text
    assert(!au_accept(&rec, "999.2.0"));
    assert(!au_accept(&rec, "999.9.0"));
    assert(rec.tries == 1);
    assert(au_accept(&rec, "999.10.0") && au_accept(&rec, "999.10.0"));
    assert(!au_accept(&rec, "999.10.0"));
    assert(au_accept(&rec, "1000.0.0") && rec.tries == 1);
}

static void test_versions(void)
{
    static const char *const bad[] = {
        "", "999", "999.2", "999.2.", "999.2.0.1", "999.2.0-1-gabc", "v999.2.0", " 999.2.0",
        "999..0", "999.-2.0", "999.2.0 ", "1000000.0.0", "4294967297.0.0",
    };
    au_record_t rec, before;
    au_reset(&rec);
    before = rec;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        assert(!au_accept(&rec, bad[i]));
        assert(memcmp(&rec, &before, sizeof(rec)) == 0);
    }
    assert(au_accept(&rec, "999999.999999.999999") && au_valid(&rec));
}

static void test_unreached(void)
{
    au_record_t rec;
    au_runtime_t rt = { 0 };
    au_reset(&rec);
    assert(!au_checked(&rec, true));    // nothing to save
    for (int i = 0; i < AU_MAX_TRIES; i++) {
        assert(run(&rec, &rt, &GOOD, i ? AU_PERIOD_S : AU_SETTLE_S) == 1);
        assert(au_checked(&rec, false));
    }
    // Daily from here, without writing flash each time, until one gets through.
    assert(run(&rec, &rt, &GOOD, AU_UNREACHED_S - DT) == 0);
    assert(run(&rec, &rt, &GOOD, DT) == 1);
    assert(!au_checked(&rec, false) && au_valid(&rec));
    assert(run(&rec, &rt, &GOOD, AU_UNREACHED_S) == 1);
    assert(au_checked(&rec, true) && rec.unreached == 0);
    assert(run(&rec, &rt, &GOOD, AU_PERIOD_S) == 1);
}

static void test_valid(void)
{
    au_record_t rec;
    au_reset(&rec);
    assert(au_valid(&rec));
    rec.format++;
    assert(!au_valid(&rec));
    au_reset(&rec);
    rec.tries = AU_MAX_TRIES + 1;
    assert(!au_valid(&rec));
    au_reset(&rec);
    rec.unreached = AU_MAX_TRIES + 1;
    assert(!au_valid(&rec));
    au_reset(&rec);
    rec.tried[2] = 1000000;
    assert(!au_valid(&rec));
}

int main(void)
{
    test_schedule();
    test_guards();
    test_tries();
    test_versions();
    test_unreached();
    test_valid();
    return 0;
}
