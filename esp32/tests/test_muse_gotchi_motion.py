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

"""The CGotchi's screen flip from its accelerometer (boards/cheeko_gotchi_motion.h)."""

from __future__ import annotations

import math
import os
import shlex
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

STEP_MS = 200   # how often the board reads the sensor


def held(degrees: float, tilt_back: float = 0) -> tuple[int, int, int]:
    """Gravity in mg with the screen turned this far from upright, then tipped towards flat."""
    a, b = math.radians(degrees), math.radians(tilt_back)
    return (round(1000 * math.sin(a) * math.cos(b)), round(1000 * math.cos(a) * math.cos(b)),
            round(1000 * math.sin(b)))


UPRIGHT, UPSIDE_DOWN = held(0), held(180)


class GotchiMotionTest(unittest.TestCase):
    binary: Path

    @classmethod
    def setUpClass(cls) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            raise unittest.SkipTest("C compiler not available")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.binary = Path(cls.tmp.name) / "muse_gotchi_motion_harness"
        proc = subprocess.run(
            [
                *cc,
                "-std=gnu11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(ROOT / "components" / "muse"),
                str(ROOT / "tests" / "muse_gotchi_motion_harness.c"),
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

    def run_harness(self, readings: list[tuple[int, tuple[int, int, int]]]) -> list[list[int]]:
        lines = []
        for now, (x, y, z) in readings:
            # The chip sits turned on the board: its X is our -Y, its Y our -X, its Z our -Z.
            raw = struct.pack("<3h", -y * 16, -x * 16, -z * 16)
            lines.append(f"{now} {raw.hex()}")
        proc = subprocess.run([str(self.binary)], input="\n".join(lines), text=True, capture_output=True, check=True)
        return [list(map(int, line.split())) for line in proc.stdout.splitlines()]

    def flips(self, *positions: tuple[int, int, int]) -> list[int]:
        """Whether the picture is flipped after each reading, one every STEP_MS."""
        return [r[3] for r in self.run_harness([(i * STEP_MS, p) for i, p in enumerate(positions)])]

    def test_axes(self) -> None:
        for mg in ((1000, 0, 0), (0, 1000, 0), (0, 0, 1000), (-123, 456, -789)):
            with self.subTest(mg=mg):
                self.assertEqual(self.run_harness([(0, mg)])[0][:3], list(mg))

    def test_starts_upright(self) -> None:
        self.assertEqual(self.flips(*[UPRIGHT] * 10), [0] * 10)

    def test_turns_over_after_half_a_second(self) -> None:
        self.assertEqual(self.flips(*[UPSIDE_DOWN] * 5), [0, 0, 0, 1, 1])

    def test_turns_back(self) -> None:
        self.assertEqual(self.flips(*[UPSIDE_DOWN] * 4, *[UPRIGHT] * 4), [0, 0, 0, 1, 1, 1, 1, 0])

    def test_a_knock_does_not_turn_it(self) -> None:
        self.assertEqual(self.flips(*[UPSIDE_DOWN, UPSIDE_DOWN, UPRIGHT] * 5), [0] * 15)

    def test_on_its_side_keeps_the_last_way_up(self) -> None:
        for side in (held(90), held(270)):
            with self.subTest(side=side):
                self.assertEqual(self.flips(*[side] * 6), [0] * 6)
                self.assertEqual(self.flips(*[UPSIDE_DOWN] * 4, *[side] * 6)[4:], [1] * 6)

    def test_turns_only_well_past_the_diagonal(self) -> None:
        for degrees, flipped in ((135, 0), (148, 0), (152, 1), (208, 1), (212, 0), (225, 0)):
            with self.subTest(degrees=degrees):
                self.assertEqual(self.flips(*[held(degrees)] * 6)[-1], flipped)

    def test_lying_flat_keeps_the_last_way_up(self) -> None:
        # On a table the direction it leans in is noise.
        for tilt_back in (70, 90, -70, -90):
            with self.subTest(tilt_back=tilt_back):
                self.assertEqual(self.flips(*[held(180, tilt_back)] * 6), [0] * 6)
                self.assertEqual(self.flips(*[UPSIDE_DOWN] * 4, *[held(0, tilt_back)] * 6)[4:], [1] * 6)

    def test_leaning_back_still_turns(self) -> None:
        self.assertEqual(self.flips(*[held(180, 45)] * 4)[-1], 1)

    def test_time_without_readings_does_not_count(self) -> None:
        # Not read while recording, touched or asleep: the half second starts again.
        out = self.run_harness([(0, UPSIDE_DOWN), (10000, UPSIDE_DOWN), (10200, UPSIDE_DOWN), (10400, UPSIDE_DOWN),
                                (10600, UPSIDE_DOWN)])
        self.assertEqual([r[3] for r in out], [0, 0, 0, 0, 1])


if __name__ == "__main__":
    unittest.main()
