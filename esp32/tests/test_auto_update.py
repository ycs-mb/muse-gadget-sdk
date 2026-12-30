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

"""Automatic updates: when to check, when a release is stable, when to go back."""

from __future__ import annotations

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class AutoUpdateTest(unittest.TestCase):
    def compile_and_run(self, *args: str) -> None:
        compiler = shlex.split(os.environ.get("CC", "cc"))
        if not compiler or shutil.which(compiler[0]) is None:
            self.skipTest("C compiler unavailable")
        with tempfile.TemporaryDirectory() as name:
            binary = Path(name) / "auto-update-test"
            compiled = subprocess.run(
                [*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "main"),
                 str(ROOT / "main/auto_update_policy.c"), *args, "-o", str(binary)],
                capture_output=True, text=True,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_policy(self) -> None:
        self.compile_and_run(str(ROOT / "tests/auto_update_harness.c"))

    def test_device(self) -> None:
        with tempfile.TemporaryDirectory() as name:
            (Path(name) / "sdkconfig.h").write_text(
                "#define CONFIG_HOMEHUB_OTA_AUTO 1\n"
                '#define CONFIG_HOMEHUB_OTA_RELEASE_URL "https://example.com/latest/gotchi2.bin"\n'
                '#define CONFIG_HOMEHUB_OTA_ROLLBACK_URL_PREFIX "https://example.com/gotchi2-v"\n'
            )
            # Type-check log arguments without printing or making them unused.
            (Path(name) / "esp_log.h").write_text(
                "#include <stdio.h>\n"
                "#define ESP_LOGI(tag, ...) ((void)(tag), (void)sizeof(printf(__VA_ARGS__)))\n"
                "#define ESP_LOGW ESP_LOGI\n#define ESP_LOGE ESP_LOGI\n"
            )
            self.compile_and_run(
                "-D_GNU_SOURCE", "-DLINK_FAKE_CUSTOM_TASKS=1", "-I", name,
                "-I", str(ROOT / "tests/link_fakes"), str(ROOT / "tests/auto_update_device_harness.c"),
            )


if __name__ == "__main__":
    unittest.main()
