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

import importlib.util
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "tools/muse/sign_release.py"
HAVE_TOOLS = all(importlib.util.find_spec(m) for m in ("espsecure", "cryptography"))


def app_image(version: str = "999.1.0", extra: bytes = b"") -> bytes:
    header = bytes([0xE9]) + bytes(31)
    desc = struct.pack("<II8s32s", 0xABCD5432, 0, b"", version.encode())
    body = header + desc + bytes(4000) + extra
    return body + bytes(-len(body) % 4096)


@unittest.skipUnless(HAVE_TOOLS, "needs ESP-IDF's Python environment")
class MuseSignReleaseTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.key = cls.make_key(3072)

    @staticmethod
    def make_key(bits: int) -> str:
        from cryptography.hazmat.primitives import serialization
        from cryptography.hazmat.primitives.asymmetric import rsa
        return rsa.generate_private_key(65537, bits).private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption()).decode()

    def sign(self, image: bytes, key: str | None, version: str = "999.1.0"):
        with tempfile.TemporaryDirectory() as name:
            unsigned, signed = Path(name, "in.bin"), Path(name, "out.bin")
            unsigned.write_bytes(image)
            env = {k: v for k, v in os.environ.items() if k != "FIRMWARE_SIGNING_KEY"}
            if key is not None:
                env["FIRMWARE_SIGNING_KEY"] = key
            ran = subprocess.run(
                [sys.executable, str(SCRIPT), "--version", version, str(unsigned), str(signed)],
                env=env, capture_output=True, text=True)
            return ran, signed.read_bytes() if signed.exists() else None

    def assert_refused(self, reason: str, *args: str | bytes | None, **kwargs: str) -> None:
        ran, signed = self.sign(*args, **kwargs)
        self.assertNotEqual(ran.returncode, 0)
        self.assertIn(reason, ran.stderr)
        self.assertIsNone(signed)

    def test_signs_and_does_not_print_the_key(self) -> None:
        image = app_image()
        ran, signed = self.sign(image, self.key)
        self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
        self.assertEqual(signed[:len(image)], image)
        self.assertEqual(len(signed), len(image) + 4096)
        for line in self.key.splitlines()[1:-1]:
            self.assertNotIn(line, ran.stdout + ran.stderr)

    def test_refuses_unsafe_keys(self) -> None:
        dev = (ROOT / "dev_signing_key.pem").read_text()
        self.assert_refused("it is public", app_image(), dev)
        self.assert_refused("must be RSA-3072", app_image(), self.make_key(2048))
        self.assert_refused("not set", app_image(), None)
        self.assert_refused("not an unencrypted PEM", app_image(), "garbage")

    def test_refuses_unsafe_images(self) -> None:
        token = b"mgst_" + b"x" * 42 + b"A"
        self.assert_refused("contains an SDK token", app_image(extra=token), self.key)
        self.assert_refused("is version 999.0.0", app_image("999.0.0"), self.key)
        self.assert_refused("not an ESP-IDF app image", bytes(4096), self.key)


if __name__ == "__main__":
    unittest.main()
