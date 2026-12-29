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

from __future__ import annotations

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class LinkSdkTokenTest(unittest.TestCase):
    """The SDK token survives an update whose image has none."""

    def boot(self, built_in: str, saved: str, *args: str) -> list[str]:
        compiler = shlex.split(os.environ.get("CC", "cc"))
        if not compiler or shutil.which(compiler[0]) is None:
            self.skipTest("C compiler unavailable")
        with tempfile.TemporaryDirectory() as name:
            tmp = Path(name)
            (tmp / "esp_mac.h").write_text(
                "#pragma once\n#include <stdint.h>\ntypedef int esp_err_t;\n"
                "#define ESP_OK 0\ntypedef enum { ESP_MAC_WIFI_STA } esp_mac_type_t;\n"
                "esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type);\n"
            )
            binary = tmp / "sdk-token-test"
            compiled = subprocess.run(
                [*compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-Wno-unused-variable",  # The fake log macros drop TAG.
                 f'-DCONFIG_GADGET_SDK_TOKEN="{built_in}"',
                 '-DCONFIG_HOMEHUB_BLE_NAME_PREFIX="MuseGadget"',
                 '-DCONFIG_HOMEHUB_BLE_NAME_SUFFIX=""',
                 "-I", str(tmp), "-I", str(ROOT / "tests/link_fakes"), "-I", str(ROOT / "main"),
                 str(ROOT / "main/identity.c"), str(ROOT / "tests/link_sdk_token_harness.c"),
                 "-o", str(binary)],
                capture_output=True, text=True,
            )
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            ran = subprocess.run([str(binary), saved, *args], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            return ran.stdout.strip().split("|")

    def test_build_with_token_saves_it_once(self) -> None:
        self.assertEqual(self.boot("mgst_new", ""), ["mgst_new", "mgst_new", "1"])
        self.assertEqual(self.boot("mgst_new", "mgst_new"), ["mgst_new", "mgst_new", "0"])

    def test_build_without_token_uses_the_saved_one(self) -> None:
        self.assertEqual(self.boot("", "mgst_saved"), ["mgst_saved", "mgst_saved", "0"])

    def test_build_with_a_new_token_replaces_the_saved_one(self) -> None:
        self.assertEqual(self.boot("mgst_new", "mgst_old"), ["mgst_new", "mgst_new", "1"])

    def test_no_token_anywhere(self) -> None:
        self.assertEqual(self.boot("", ""), ["(none)", "", "0"])

    def test_failed_save_still_uses_the_built_in_token(self) -> None:
        self.assertEqual(self.boot("mgst_new", "", "fail"), ["mgst_new", "", "1"])

    def test_token_is_loaded_after_storage_and_before_use(self) -> None:
        app = (ROOT / "main/app.c").read_text()
        body = app[app.index("void app_run(void)"):]
        load = body.index("identity_load_sdk_token();")
        self.assertLess(body.index("config_store_init();"), load)
        self.assertLess(load, body.index("identity_sdk_token()"))


if __name__ == "__main__":
    unittest.main()
