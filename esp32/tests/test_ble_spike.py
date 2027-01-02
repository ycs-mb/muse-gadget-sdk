# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""SPIKE ONLY (CGOTCHI-24A): protocol v3's safe_to_restart() decision, and that the spike stays out of a normal build."""

from __future__ import annotations

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include "spike_safe.h"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define SAYS(what, field) do { spike_state_t s = { .field = true }; \
    CHECK(spike_unsafe(&s) && !strcmp(spike_unsafe(&s), what)); } while (0)
int main(void) {
    spike_state_t none = { 0 };
    CHECK(!spike_unsafe(&none));
    SAYS("recording", recording);
    SAYS("saving", saving);
    SAYS("ask-muse-held", held_audio);
    SAYS("in-turn", in_turn);
    SAYS("updating", updating);
    SAYS("unconfirmed", unconfirmed);
    SAYS("setup", setup);
    /* Any single reason is enough, whatever else is true. */
    for (int bits = 1; bits < 128; bits++) {
        spike_state_t s = { bits & 1, bits & 2, bits & 4, bits & 8, bits & 16, bits & 32, bits & 64 };
        CHECK(spike_unsafe(&s));
    }
    return 0;
}
"""


class SpikeSafeTest(unittest.TestCase):
    def test_every_reason_blocks_a_restart(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "h.c"
            src.write_text(HARNESS)
            out = Path(tmp) / "h"
            subprocess.run([*cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "main"),
                            str(src), "-o", str(out)], check=True)
            proc = subprocess.run([str(out)], text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, proc.stdout)

    def test_off_unless_the_spike_profile_asks(self) -> None:
        on = [p.name for p in [*ROOT.glob("devices/sdkconfig*"), *ROOT.glob("sdkconfig*")]
              if p.is_file() and "CONFIG_MUSE_BLE_SPIKE=y" in p.read_text()]
        self.assertEqual(on, ["sdkconfig.cgotchi24a-spike"])
        kconfig = (ROOT / "components/muse/Kconfig").read_text()
        self.assertIn("default n", kconfig.split("config MUSE_BLE_SPIKE")[1].split("config ")[0])

    def test_no_update_url_in_the_spike_profile(self) -> None:
        profile = (ROOT / "devices/sdkconfig.cgotchi24a-spike").read_text()
        self.assertIn('CONFIG_HOMEHUB_OTA_RELEASE_URL=""', profile)

    def test_relay_flag_is_erased_before_bluetooth_starts(self) -> None:
        source = (ROOT / "main/ble_spike.c").read_text()
        init = source.split("void ble_spike_init(void)")[1]
        self.assertLess(init.index('flag_erase("relay")'), init.index("s_relay = true"))

    def test_bluetooth_needs_a_stopped_radio(self) -> None:
        source = (ROOT / "main/ble_spike.c").read_text()
        window = source.split("static void window_task(")[1].split("bool ble_spike_keeper_park")[0]
        self.assertLess(window.index("off == ESP_OK && !cut"), window.index("bt_start("))
        relay = source.split("void ble_spike_relay_run(void)")[1].split("// ---- Commands")[0]
        self.assertLess(relay.index("if (off == ESP_OK)"), relay.index("bt_start("))


if __name__ == "__main__":
    unittest.main()
