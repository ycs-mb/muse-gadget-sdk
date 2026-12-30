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
import re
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
                "-DCONFIG_MUSE_CHEEKO_GOTCHI_V2=1",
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
            # V2's chip is on the back of the board: its X is ours, its Y and Z are turned round.
            raw = struct.pack("<3h", x * 16, -y * 16, -z * 16)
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

    def test_readings_from_a_v2(self) -> None:
        # What the chip gave (X, Y, Z in mg) as the user held it each way, 999.1.6 on 2026-12-30.
        for edge, chip in ((TOP, (5, -948, 18)), (RIGHT, (993, -12, -4)), (BOTTOM, (59, 1041, -37)),
                           (TOP, (-3, -977, 19))):
            with self.subTest(edge=edge, chip=chip):
                raw = struct.pack("<3h", *(v * 16 for v in chip)).hex()
                lines = "\n".join(f"{i * STEP_MS} {raw}" for i in range(6))
                out = subprocess.run([str(self.binary)], input=lines, text=True, capture_output=True, check=True)
                self.assertEqual(int(out.stdout.split()[-1]), edge)

    def test_starts_with_the_keys_on_top(self) -> None:
        self.assertEqual(self.edges(*[UPRIGHT[TOP]] * 10), [TOP] * 10)

    def test_turns_to_each_edge_after_a_second(self) -> None:
        for edge in (BOTTOM, RIGHT, LEFT):
            with self.subTest(edge=edge):
                self.assertEqual(self.edges(*[UPRIGHT[edge]] * 7), [TOP] * 5 + [edge] * 2)

    def test_turns_between_any_two(self) -> None:
        for a in range(4):
            for b in range(4):
                with self.subTest(a=a, b=b):
                    out = self.edges(*[UPRIGHT[a]] * 6, *[UPRIGHT[b]] * 6)
                    self.assertEqual((out[5], out[10], out[11]), (a, a, b))

    def test_a_knock_does_not_turn_it(self) -> None:
        self.assertEqual(self.edges(*[*[UPRIGHT[RIGHT]] * 4, UPRIGHT[TOP]] * 4), [TOP] * 20)

    def test_moving_it_does_not_turn_it(self) -> None:
        # Swung or carried, the sensor reads more or less than gravity.
        for g in (0.7, 1.3):
            with self.subTest(g=g):
                self.assertEqual(self.edges(*[tuple(round(v * g) for v in UPRIGHT[RIGHT])] * 10), [TOP] * 10)

    def test_passing_through_an_edge_does_not_count_for_the_next(self) -> None:
        self.assertEqual(self.edges(*[UPRIGHT[RIGHT]] * 5, *[UPRIGHT[BOTTOM]] * 6), [TOP] * 10 + [BOTTOM])

    def test_turns_only_well_past_the_diagonal(self) -> None:
        for degrees, edge in ((45, TOP), (63, TOP), (67, RIGHT), (113, RIGHT), (117, TOP), (153, TOP), (157, BOTTOM),
                              (203, BOTTOM), (207, TOP), (243, TOP), (247, LEFT), (293, LEFT), (297, TOP)):
            with self.subTest(degrees=degrees):
                self.assertEqual(self.edges(*[held(degrees)] * 8)[-1], edge)

    def test_diagonal_keeps_each_edge(self) -> None:
        for edge, degrees in ((RIGHT, 45), (RIGHT, 135), (BOTTOM, 135), (BOTTOM, 225), (LEFT, 225), (LEFT, 315)):
            with self.subTest(edge=edge, degrees=degrees):
                self.assertEqual(self.edges(*[UPRIGHT[edge]] * 6, *[held(degrees)] * 8)[6:], [edge] * 8)

    def test_lying_flat_keeps_the_last_edge(self) -> None:
        # On a table the direction it leans in is noise.
        for tilt_back in (55, 70, 90, -55, -70, -90):
            for degrees in (0, 90, 180, 270):
                with self.subTest(tilt_back=tilt_back, degrees=degrees):
                    self.assertEqual(self.edges(*[UPRIGHT[LEFT]] * 6, *[held(degrees, tilt_back)] * 8)[6:], [LEFT] * 8)

    def test_leaning_back_still_turns(self) -> None:
        self.assertEqual(self.edges(*[held(90, 45)] * 6)[-1], RIGHT)

    def test_time_without_readings_does_not_count(self) -> None:
        # Not read while recording, touched or asleep: the second starts again.
        down = UPRIGHT[BOTTOM]
        out = self.run_harness([(0, down), (10000, down), (10200, down), (10400, down), (10600, down),
                                (10800, down), (11000, down)])
        self.assertEqual([r[3] for r in out], [TOP] * 6 + [BOTTOM])


class GotchiTurnTableTest(unittest.TestCase):
    """The panel, touch and hints in s_turns, against the one way up seen on the glass.

    MADCTL's MX and MY reverse the panel's own columns and rows, whether or not
    MV exchanges them. The makers' two setups agree: portrait, nothing reversed
    and no gap (hardware_test/main/cheeko_self_test.c), and landscape, MV and MY
    with a gap of 24. So lines 0 to 295 of the 320 are the ones on the glass.
    """

    PANEL_W, PANEL_H, GRAM_H = 240, 296, 320
    EDGES = ("TOP", "BOTTOM", "RIGHT", "LEFT")

    @classmethod
    def setUpClass(cls) -> None:
        source = (ROOT / "components/muse/boards/board_cheeko_gotchi.c").read_text()
        hint = r"\{\s*LV_ALIGN_(\w+), (-?\d+), (-?\d+)\s*\}"
        rows = re.findall(
            r'\[GOTCHI_(\w+)_UP\] = \{\s*"[^"]+", (\w+), (\w+), (\w+), (\w+), (\w+), LV_DISPLAY_ROTATION_(\d+),\s*'
            + hint + r",\s*" + hint, source)
        gap = {"0": 0, "LCD_GAP": int(re.search(r"#define LCD_GAP (\d+)", source).group(1))}
        cls.turns = {}
        for edge, swap, mx, my, gap_x, gap_y, rotation, *hints in rows:
            cls.turns[edge] = {
                "swap": swap == "true", "mx": mx == "true", "my": my == "true",
                "gap": (gap[gap_x], gap[gap_y]), "rotation": int(rotation),
                "talk": (hints[0], int(hints[1]), int(hints[2])), "aux": (hints[3], int(hints[4]), int(hints[5])),
            }

    def size(self, turn) -> tuple[int, int]:
        return (self.PANEL_H, self.PANEL_W) if turn["swap"] else (self.PANEL_W, self.PANEL_H)

    def glass(self, turn, x: int, y: int) -> tuple[int, int]:
        """The panel's own column and row for a pixel of the picture."""
        col, row = x + turn["gap"][0], y + turn["gap"][1]
        if turn["swap"]:
            col, row = row, col
        return (self.PANEL_W - 1 - col if turn["mx"] else col, self.GRAM_H - 1 - row if turn["my"] else row)

    def touched(self, turn, x: int, y: int) -> tuple[int, int]:
        """LVGL 9.5's lv_display_rotate_point, from the keys-on-top frame the touch chip reports in."""
        w, h = self.PANEL_H, self.PANEL_W
        return {0: (x, y), 90: (h - y - 1, x), 180: (w - x - 1, h - y - 1), 270: (y, w - x - 1)}[turn["rotation"]]

    def points(self):
        return [(x, y) for x in (0, 1, 100, 294, 295) for y in (0, 1, 70, 238, 239)]

    def test_every_edge_is_listed(self) -> None:
        self.assertEqual(tuple(self.turns), self.EDGES)

    def test_keys_on_top_is_the_way_seen_on_the_device(self) -> None:
        top = self.turns["TOP"]
        self.assertEqual((top["swap"], top["mx"], top["my"], top["gap"], top["rotation"]),
                         (True, False, True, (24, 0), 0))

    def test_the_makers_portrait_has_the_right_edge_up(self) -> None:
        right = self.turns["RIGHT"]
        self.assertEqual((right["swap"], right["mx"], right["my"], right["gap"]), (False, False, False, (0, 0)))

    def test_a_tap_lands_on_the_pixel_under_the_finger(self) -> None:
        for edge, turn in self.turns.items():
            for x, y in self.points():
                with self.subTest(edge=edge, x=x, y=y):
                    self.assertEqual(self.glass(turn, *self.touched(turn, x, y)), self.glass(self.turns["TOP"], x, y))

    def test_the_picture_fills_the_glass(self) -> None:
        for edge, turn in self.turns.items():
            w, h = self.size(turn)
            corners = {self.glass(turn, x, y) for x in (0, w - 1) for y in (0, h - 1)}
            with self.subTest(edge=edge):
                self.assertEqual(corners, {(0, 0), (0, 295), (239, 0), (239, 295)})

    def test_the_named_edge_is_the_top_of_the_picture(self) -> None:
        # The middle of each edge of the keys-on-top picture.
        middles = {"TOP": (148, 0), "BOTTOM": (148, 239), "RIGHT": (295, 120), "LEFT": (0, 120)}
        for edge, turn in self.turns.items():
            with self.subTest(edge=edge):
                self.assertEqual(self.touched(turn, *middles[edge])[1], 0)

    def test_the_hints_are_beside_their_keys(self) -> None:
        # The keys are along the keys-on-top edge: the middle one, and Vol+ on its right.
        for edge, turn in self.turns.items():
            w, h = self.size(turn)
            for name, key in (("talk", (295, 0)), ("aux", (148, 0))):
                align, dx, dy = turn[name]
                if align == "DEFAULT":
                    continue
                x = (0 if "LEFT" in align else w - 1 if "RIGHT" in align else w // 2) + dx
                y = (0 if "TOP" in align else h - 1 if "BOTTOM" in align else h // 2) + dy
                kx, ky = self.touched(turn, *key)
                with self.subTest(edge=edge, hint=name):
                    self.assertLessEqual(abs(x - kx) + abs(y - ky), 40)


if __name__ == "__main__":
    unittest.main()
