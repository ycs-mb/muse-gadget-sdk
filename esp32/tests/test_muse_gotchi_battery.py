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

"""The CGotchi V2's battery level from its sense pin (boards/cheeko_gotchi_battery.h)."""

from __future__ import annotations

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class GotchiBatteryTest(unittest.TestCase):
    binary: Path

    @classmethod
    def setUpClass(cls) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            raise unittest.SkipTest("C compiler not available")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.binary = Path(cls.tmp.name) / "muse_gotchi_battery_harness"
        proc = subprocess.run(
            [
                *cc,
                "-std=gnu11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(ROOT / "components" / "muse"),
                str(ROOT / "tests" / "muse_gotchi_battery_harness.c"),
                "-o",
                str(cls.binary),
            ],
            cwd=ROOT,
            text=True,
            capture_output=True,
        )
        if proc.returncode:
            raise AssertionError(proc.stdout + proc.stderr)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def levels(self, *sense_mv: int) -> list[tuple[int, int]]:
        """(percent, pack mV) after each reading of the sense pin."""
        proc = subprocess.run([str(self.binary)], input="\n".join(map(str, sense_mv)), text=True,
                              capture_output=True, check=True)
        return [tuple(map(int, line.split())) for line in proc.stdout.splitlines()]

    def test_pin_sees_half_the_pack(self) -> None:
        self.assertEqual(self.levels(1905), [(50, 3810)])

    def test_curve(self) -> None:
        for sense, pct in ((1600, 0), (1650, 0), (1825, 20), (1840, 24), (1935, 60), (2025, 85), (2075, 100),
                           (2110, 100)):
            with self.subTest(sense=sense):
                self.assertEqual(self.levels(sense), [(pct, sense * 2)])

    def test_never_falls_as_the_voltage_rises(self) -> None:
        pcts = [self.levels(sense)[0][0] for sense in range(1500, 2251, 5)]
        self.assertEqual(pcts, sorted(pcts))
        self.assertEqual((pcts[0], pcts[-1]), (0, 100))

    def test_no_battery(self) -> None:
        # A floating or grounded pin isn't an empty battery.
        self.assertEqual(self.levels(0, 1499, 2251, 3100), [(-1, 0)] * 4)

    def test_smooths_a_dip(self) -> None:
        # The speaker pulls the pack down 200 mV for one reading.
        full, dip, *_, settled = self.levels(1950, 1850, *[1950] * 12)
        self.assertEqual(full, (63, 3900))
        self.assertEqual(dip[1], 3850)
        self.assertAlmostEqual(settled[1], 3900, delta=2)

    def test_battery_put_back(self) -> None:
        # The old pack's voltage doesn't carry over.
        self.assertEqual(self.levels(2075, 0, 1825), [(100, 4150), (-1, 0), (20, 3650)])


if __name__ == "__main__":
    unittest.main()
