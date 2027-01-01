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

"""The dictaphone's notes in flash (muse_note_store.c), on a fake flash that loses power."""

from __future__ import annotations

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class NoteStoreTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            raise unittest.SkipTest("C compiler not available")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = Path(cls.tmp.name) / "muse_note_store_harness"
        command = [*cc, "-g", "-O1", "-std=gnu11", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror",
                   "-I", str(ROOT / "simulator" / "compat"), "-I", str(ROOT / "simulator" / "src"),
                   "-I", str(ROOT / "components" / "muse"),
                   str(ROOT / "tests" / "muse_note_store_harness.c"),
                   str(ROOT / "components" / "muse" / "muse_note_store.c"),
                   "-lm", "-lpthread", "-o", str(cls.binary)]
        # Without the sanitizers' runtimes, plain.
        proc = subprocess.run([*command, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
                              text=True, capture_output=True)
        if proc.returncode:
            proc = subprocess.run(command, text=True, capture_output=True)
        if proc.returncode:
            raise AssertionError(f"C harness failed to compile:\n{proc.stdout}\n{proc.stderr}")

    def run_test(self, name: str, seed: int = 1) -> None:
        proc = subprocess.run([str(self.binary), name, str(seed)], text=True, capture_output=True, timeout=120)
        self.assertEqual(proc.returncode, 0, proc.stderr)

    def test_ring(self) -> None:
        """New notes take the oldest ones' place, whole, and only when there's no other."""
        self.run_test("ring")

    def test_out_of_order_delete(self) -> None:
        self.run_test("out_of_order_delete")

    def test_sequence(self) -> None:
        """Numbers and sectors go on after a restart, past deleted notes too."""
        self.run_test("sequence")

    def test_wear(self) -> None:
        self.run_test("wear")

    def test_edges(self) -> None:
        """Unmounted, empty, cancelled, and exactly full sectors."""
        self.run_test("edges")

    def test_interrupted(self) -> None:
        self.run_test("interrupted")

    def test_cancel_when_full(self) -> None:
        """Recording alone pushes no other note out; keeping the recording does."""
        self.run_test("cancel_when_full")

    def test_partial(self) -> None:
        self.run_test("partial")

    def test_too_long(self) -> None:
        self.run_test("too_long")

    def test_garbage(self) -> None:
        """What an earlier firmware left there isn't a note."""
        self.run_test("garbage")

    def test_bad_flash(self) -> None:
        self.run_test("bad_flash")

    def test_power_cuts(self) -> None:
        """The power fails in every write and erase, done in part, and the notes are still right."""
        for seed in range(1, 7):
            with self.subTest(seed=seed):
                self.run_test("power_cuts", seed)

    def test_soak(self) -> None:
        for seed in range(1, 9):
            with self.subTest(seed=seed):
                self.run_test("soak", seed)


if __name__ == "__main__":
    unittest.main()
