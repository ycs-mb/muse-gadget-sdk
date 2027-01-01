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

"""Builds muse_voice_harness.c, for the test_muse_voice_*.py tests."""

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / "components" / "muse"
SIM = ROOT / "simulator"


class VoiceHarnessTest(unittest.TestCase):
    FLAGS: tuple[str, ...] = ()

    @classmethod
    def setUpClass(cls) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            raise unittest.SkipTest("C compiler not available")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.binary = Path(cls.tmp.name) / "muse_voice_harness"
        includes = [ROOT / "tests" / "voice_fakes", SIM / "compat", SIM / "src", MUSE]
        proc = subprocess.run(
            [*cc, "-std=gnu11", "-D_GNU_SOURCE", *cls.FLAGS, *(f"-I{d}" for d in includes),
             str(ROOT / "tests" / "muse_voice_harness.c"), str(MUSE / "muse_state.c"),
             str(SIM / "src" / "sim_platform.c"), "-o", str(cls.binary), "-lm", "-lpthread"],
            text=True, capture_output=True)
        if proc.returncode:
            raise AssertionError(proc.stdout + proc.stderr)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def play(self, *script: str) -> str:
        proc = subprocess.run([str(self.binary), *script], text=True, capture_output=True, check=True,
                              timeout=20)
        return proc.stdout.strip()
