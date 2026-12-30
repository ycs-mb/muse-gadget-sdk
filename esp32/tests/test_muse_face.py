#!/usr/bin/env python3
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

"""The CGotchi face renderer (avatar/sheldon_face.c), compiled and run on the host."""

import ctypes
import pathlib
import random
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
BOOT, IDLE, LISTENING, THINKING, SPEAKING, ERROR, OFF = range(7)

# The expression names, in muse_face.h's order.
FACES = re.findall(r"MUSE_FACE_(\w+),", (ROOT / "components" / "muse" / "muse_face.h").read_text())
FACES = FACES[:FACES.index("COUNT")]


class Pose(ctypes.Structure):
    _fields_ = [("mode", ctypes.c_int), ("t", ctypes.c_float), ("mode_t", ctypes.c_float),
                ("level", ctypes.c_float), ("happy", ctypes.c_float), ("idle_secs", ctypes.c_float)]


class Rect(ctypes.Structure):
    _fields_ = [(n, ctypes.c_int16) for n in ("x", "y", "w", "h")]


class Face:
    """A fresh copy of the renderer: its state is static."""

    loaded = 0

    def __init__(self, lib: pathlib.Path) -> None:
        Face.loaded += 1
        copy = lib.with_name(f"face{Face.loaded}.so")
        shutil.copy(lib, copy)
        self.c = ctypes.CDLL(str(copy))
        w, h = ctypes.c_int(), ctypes.c_int()
        self.c.muse_face_size(ctypes.byref(w), ctypes.byref(h))
        self.w, self.h = w.value, h.value
        self.t = 0.0

    def render(self, mode: int, mode_t: float = 1.0, level: float = 0, happy: float = 0,
               idle: float = 0, dt: float = 0.04) -> str:
        self.t += dt
        self.c.muse_pixel_render(ctypes.byref(Pose(mode, self.t, mode_t, level, happy, idle)))
        return FACES[self.c.muse_face_expression()]

    def pixels(self, x0: int = 0, x1: int = -1, y0: int = 0, y1: int = -1) -> list[int]:
        x1 = self.w - 1 if x1 < 0 else x1
        y1 = self.h - 1 if y1 < 0 else y1
        w = x1 - x0 + 1
        buf = (ctypes.c_uint16 * (w * (y1 - y0 + 1) + 1))()
        buf[-1] = 0xBEEF   # nothing may write past the area
        self.c.muse_pixel_scale(buf, w, x0, x1, y0, y1)
        assert buf[-1] == 0xBEEF
        return buf[:-1]

    def dirty(self) -> list[tuple[int, int, int, int]]:
        rects = (Rect * 2)()
        return [(r.x, r.y, r.w, r.h) for r in rects[:self.c.muse_face_dirty(rects)]]


class MuseFaceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory()
        cls.lib = pathlib.Path(cls.tmp.name) / "face.so"
        subprocess.run(
            ["cc", "-shared", "-fPIC", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror",
             "-I", str(ROOT / "components" / "muse"), "-I", str(ROOT / "avatar"),
             str(ROOT / "avatar" / "sheldon_face.c"), str(ROOT / "avatar" / "sheldon_face_data.c"),
             "-lm", "-o", str(cls.lib)],
            check=True,
        )

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def test_fits_the_cgotchi_panel(self) -> None:
        face = Face(self.lib)
        self.assertEqual(len(FACES), 19)
        self.assertLessEqual(face.w, 296)
        self.assertLessEqual(face.h, 240 - 20)   # under the status line

    def test_device_states(self) -> None:
        face = Face(self.lib)
        self.assertEqual(face.render(BOOT, 0.1), "SLEEPING")
        self.assertEqual(face.render(IDLE, 1.0), "NEUTRAL")
        self.assertEqual(face.render(LISTENING), "LISTENING")
        self.assertEqual(face.render(THINKING, 1.0), "THINKING")
        self.assertEqual(face.render(THINKING, 4.0), "PONDERING")
        self.assertEqual(face.render(SPEAKING), "SPEAKING")
        self.assertEqual(face.render(IDLE, 0.0), "PROUD")          # the reply was said
        self.assertEqual(face.render(IDLE, 3.0, dt=3.0), "NEUTRAL")
        self.assertEqual(face.render(ERROR, 0.5), "CONFUSED")
        self.assertEqual(face.render(ERROR, 2.5), "ANNOYED")
        self.assertEqual(face.render(IDLE, 60, idle=60), "BORED")
        self.assertEqual(face.render(IDLE, 90, idle=90), "SLEEPING")
        self.assertEqual(face.render(IDLE, 2, idle=90), "NEUTRAL")   # just back from a long reply
        self.assertEqual(face.render(OFF, 1.5), "SLEEPING")

    def test_skin_is_standard_rgb565(self) -> None:
        """Red in the high bits, as the panel is set up for: skin, not blue."""
        base = (ctypes.c_uint16 * (154 * 214)).in_dll(ctypes.CDLL(str(self.lib)), "sheldon_base")
        self.assertEqual(base[70 * 154 + 77], 0xF71A)   # forehead, about (240, 224, 208)

    def test_generator_packs_skin(self) -> None:
        try:
            import numpy as np
            sys.path.insert(0, str(ROOT / "tools"))
            from gen_sheldon_face import rgb565
        except ImportError:
            self.skipTest("needs Pillow and numpy")
        self.assertEqual(int(rgb565(np.array([[(230, 180, 150)]], np.uint8))[0]), 0xE5B2)

    def test_every_expression_is_reachable(self) -> None:
        face = Face(self.lib)
        seen = set()
        for mode in (BOOT, IDLE, LISTENING, THINKING, SPEAKING, ERROR, OFF):
            for i in range(1400):
                mode_t = i * 0.05
                seen.add(face.render(mode, mode_t, idle=mode_t, dt=0.05))
        for _ in range(6):   # six pets, six reactions
            seen.add(face.render(IDLE, happy=1))
            face.render(IDLE)
        self.assertEqual(seen, set(FACES))

    def test_pet_never_hides_a_voice_state(self) -> None:
        face = Face(self.lib)
        for mode, want in ((LISTENING, "LISTENING"), (THINKING, "THINKING"), (SPEAKING, "SPEAKING")):
            self.assertEqual(face.render(mode, happy=1), want)

    def test_mouth_follows_the_voice(self) -> None:
        face = Face(self.lib)
        for _ in range(10):
            face.render(SPEAKING, level=0)
        quiet = face.pixels()
        for _ in range(10):
            face.render(SPEAKING, level=1.0)
        self.assertNotEqual(quiet, face.pixels())

    def test_strips_match_the_whole_frame(self) -> None:
        face = Face(self.lib)
        for mode, mode_t in ((IDLE, 1), (THINKING, 0.7), (BOOT, 0.2), (ERROR, 0.05)):
            face.render(mode, mode_t)
            whole = face.pixels()
            for x0, x1 in ((0, face.w - 1), (0, 0), (30, 101), (face.w - 3, face.w - 1)):
                for y0 in range(0, face.h, 16):
                    y1 = min(y0 + 15, face.h - 1)
                    want = [p for y in range(y0, y1 + 1) for p in whole[y * face.w + x0:y * face.w + x1 + 1]]
                    self.assertEqual(face.pixels(x0, x1, y0, y1), want)

    def test_dirty_areas_cover_every_change(self) -> None:
        face = Face(self.lib)
        rng = random.Random(1)
        shown = [None] * (face.w * face.h)
        mode, mode_t, happy, skipped = IDLE, 0.0, 0.0, 0
        for i in range(2500):
            if rng.random() < 0.02:
                mode, mode_t = rng.randrange(7), 0.0
            if rng.random() < 0.02:
                happy = 1.0 - happy
            mode_t += 0.04
            face.render(mode, mode_t, level=rng.random() if i % 3 == 0 else 0.3, happy=happy, idle=mode_t)
            if rng.random() < 0.1:
                skipped += 1
                continue   # a frame rendered but never asked about
            now = face.pixels()
            for x, y, w, h in face.dirty():
                self.assertTrue(x >= 0 and y >= 0 and x + w <= face.w and y + h <= face.h)
                for row in range(y, y + h):
                    a = row * face.w + x
                    shown[a:a + w] = now[a:a + w]
            self.assertTrue(shown == now, f"stale pixels after frame {i}")
        self.assertGreater(skipped, 0)

    def test_still_face_redraws_nothing(self) -> None:
        face = Face(self.lib)
        face.render(LISTENING)
        face.render(LISTENING, dt=1.0)
        face.dirty()
        face.render(LISTENING, dt=0.001)
        self.assertEqual(face.dirty(), [])


if __name__ == "__main__":
    unittest.main()
