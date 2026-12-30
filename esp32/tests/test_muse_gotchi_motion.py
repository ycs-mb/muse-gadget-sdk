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

"""Which way up the CGotchi is held, from its accelerometer (boards/cheeko_gotchi_motion.h)."""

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


# The edges, as gotchi_edge_t numbers them, and the turn that brings each one up.
TOP, BOTTOM, RIGHT, LEFT = range(4)
UPRIGHT = {TOP: held(0), BOTTOM: held(180), RIGHT: held(90), LEFT: held(270)}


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

    def edges(self, *positions: tuple[int, int, int]) -> list[int]:
        """The edge that's up after each reading, one every STEP_MS."""
        return [r[3] for r in self.run_harness([(i * STEP_MS, p) for i, p in enumerate(positions)])]

    def test_axes(self) -> None:
        for mg in ((1000, 0, 0), (0, 1000, 0), (0, 0, 1000), (-123, 456, -789)):
            with self.subTest(mg=mg):
                self.assertEqual(self.run_harness([(0, mg)])[0][:3], list(mg))

    def test_starts_with_the_keys_on_top(self) -> None:
        self.assertEqual(self.edges(*[UPRIGHT[TOP]] * 10), [TOP] * 10)

    def test_turns_to_each_edge_after_half_a_second(self) -> None:
        for edge in (BOTTOM, RIGHT, LEFT):
            with self.subTest(edge=edge):
                self.assertEqual(self.edges(*[UPRIGHT[edge]] * 5), [TOP, TOP, TOP, edge, edge])

    def test_turns_between_any_two(self) -> None:
        for a in range(4):
            for b in range(4):
                with self.subTest(a=a, b=b):
                    out = self.edges(*[UPRIGHT[a]] * 4, *[UPRIGHT[b]] * 4)
                    self.assertEqual((out[3], out[6], out[7]), (a, a, b))

    def test_a_knock_does_not_turn_it(self) -> None:
        self.assertEqual(self.edges(*[UPRIGHT[RIGHT], UPRIGHT[RIGHT], UPRIGHT[TOP]] * 5), [TOP] * 15)

    def test_passing_through_an_edge_does_not_count_for_the_next(self) -> None:
        self.assertEqual(self.edges(*[UPRIGHT[RIGHT]] * 3, *[UPRIGHT[BOTTOM]] * 4), [TOP] * 6 + [BOTTOM])

    def test_turns_only_well_past_the_diagonal(self) -> None:
        for degrees, edge in ((45, TOP), (58, TOP), (62, RIGHT), (118, RIGHT), (122, TOP), (148, TOP), (152, BOTTOM),
                              (208, BOTTOM), (212, TOP), (238, TOP), (242, LEFT), (298, LEFT), (302, TOP)):
            with self.subTest(degrees=degrees):
                self.assertEqual(self.edges(*[held(degrees)] * 6)[-1], edge)

    def test_diagonal_keeps_each_edge(self) -> None:
        for edge, degrees in ((RIGHT, 45), (RIGHT, 135), (BOTTOM, 135), (BOTTOM, 225), (LEFT, 225), (LEFT, 315)):
            with self.subTest(edge=edge, degrees=degrees):
                self.assertEqual(self.edges(*[UPRIGHT[edge]] * 4, *[held(degrees)] * 6)[4:], [edge] * 6)

    def test_lying_flat_keeps_the_last_edge(self) -> None:
        # On a table the direction it leans in is noise.
        for tilt_back in (70, 90, -70, -90):
            for degrees in (0, 90, 180, 270):
                with self.subTest(tilt_back=tilt_back, degrees=degrees):
                    self.assertEqual(self.edges(*[UPRIGHT[LEFT]] * 4, *[held(degrees, tilt_back)] * 6)[4:], [LEFT] * 6)

    def test_leaning_back_still_turns(self) -> None:
        self.assertEqual(self.edges(*[held(90, 45)] * 4)[-1], RIGHT)

    def test_time_without_readings_does_not_count(self) -> None:
        # Not read while recording, touched or asleep: the half second starts again.
        down = UPRIGHT[BOTTOM]
        out = self.run_harness([(0, down), (10000, down), (10200, down), (10400, down), (10600, down)])
        self.assertEqual([r[3] for r in out], [TOP, TOP, TOP, TOP, BOTTOM])


if __name__ == "__main__":
    unittest.main()
