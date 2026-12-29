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

"""The version shown on the screen (muse_text_version)."""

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
#include "muse_text.h"
int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        puts(muse_text_version(argv[i]));
    }
    return 0;
}
"""

SHOWN = {
    "999.1.3": "1.3",
    "999.10.0": "10.0",
    "999.0.0": "0.0",
    "999.1.3-2-gabc": "1.3-2-gabc",
    # Not our prefix, so shown whole.
    "1.0.0": "1.0.0",
    "1.999.3": "1.999.3",
    "9990.1.3": "9990.1.3",
    "999": "999",
    "": "",
}


class VersionTextTest(unittest.TestCase):
    def test_leaves_out_the_999(self) -> None:
        cc = shlex.split(os.environ.get("CC", "cc"))
        if not cc or shutil.which(cc[0]) is None:
            self.skipTest("C compiler not available")
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp, "harness.c"), Path(tmp, "harness")
            source.write_text(HARNESS)
            proc = subprocess.run(
                [*cc, "-include", str(ROOT / "tests" / "host_compat.h"),
                 "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                 "-I", str(ROOT / "components" / "muse"), str(source),
                 str(ROOT / "components" / "muse" / "muse_text.c"), "-o", str(binary)],
                text=True, capture_output=True)
            self.assertEqual(proc.returncode, 0, msg=proc.stdout + proc.stderr)
            out = subprocess.run([str(binary), *SHOWN], text=True, capture_output=True, check=True)
        self.assertEqual(dict(zip(SHOWN, out.stdout.split("\n"))), SHOWN)


if __name__ == "__main__":
    unittest.main()
