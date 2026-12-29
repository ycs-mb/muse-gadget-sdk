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

"""Sign a release image for over-the-air updates, after checking it is safe to publish.

  FIRMWARE_SIGNING_KEY="$(cat key.pem)" tools/muse/sign_release.py \\
      --version 999.1.0 unsigned.bin signed.bin

Refuses an image that holds an SDK token or has another version, and a key that
is the public dev_signing_key.pem or not RSA-3072. Needs ESP-IDF's Python
environment. The key is read from the environment and never printed.
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric import rsa

ROOT = Path(__file__).resolve().parents[2]
DEV_KEY = ROOT / "dev_signing_key.pem"
SDK_TOKEN = re.compile(rb"mgst_[A-Za-z0-9_-]{43}")
# esp_app_desc_t follows the image header (24 bytes) and first segment header (8).
APP_DESC_OFFSET = 32
APP_DESC_MAGIC = 0xABCD5432
APP_VERSION_OFFSET = APP_DESC_OFFSET + 16


def public_pem(key: rsa.RSAPrivateKey) -> bytes:
    return key.public_key().public_bytes(
        serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo)


def load_key(pem: bytes) -> rsa.RSAPrivateKey:
    try:
        key = serialization.load_pem_private_key(pem, password=None)
    except (ValueError, TypeError):
        # The parser's own message could quote the input.
        sys.exit("FIRMWARE_SIGNING_KEY is not an unencrypted PEM private key")
    if not isinstance(key, rsa.RSAPrivateKey) or key.key_size != 3072:
        sys.exit("the signing key must be RSA-3072")
    dev = serialization.load_pem_private_key(DEV_KEY.read_bytes(), password=None)
    if public_pem(key) == public_pem(dev):
        sys.exit("refusing to sign with dev_signing_key.pem: it is public")
    return key


def check_image(image: bytes, version: str) -> None:
    if len(image) < APP_VERSION_OFFSET + 32 or image[0] != 0xE9 or \
            struct.unpack_from("<I", image, APP_DESC_OFFSET)[0] != APP_DESC_MAGIC:
        sys.exit("not an ESP-IDF app image")
    found = image[APP_VERSION_OFFSET:APP_VERSION_OFFSET + 32].split(b"\0")[0]
    if found != version.encode():
        sys.exit(f"the image is version {found.decode(errors='replace')}, not {version}")
    if SDK_TOKEN.search(image):
        sys.exit("the image contains an SDK token")


def espsecure(*args: str | Path) -> None:
    subprocess.run([sys.executable, "-m", "espsecure", *map(str, args)], check=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--version", required=True)
    parser.add_argument("unsigned", type=Path)
    parser.add_argument("signed", type=Path)
    args = parser.parse_args()

    pem = os.environ.pop("FIRMWARE_SIGNING_KEY", "").encode()
    if not pem.strip():
        sys.exit("FIRMWARE_SIGNING_KEY is not set")
    key = load_key(pem)
    check_image(args.unsigned.read_bytes(), args.version)

    # A private (0700) directory, removed even when signing fails.
    with tempfile.TemporaryDirectory() as name:
        key_file, public_file = Path(name, "key.pem"), Path(name, "public.pem")
        key_file.write_bytes(pem)
        public_file.write_bytes(public_pem(key))
        try:
            espsecure("sign-data", "--version", "2", "--keyfile", key_file,
                      "--output", args.signed, args.unsigned)
            espsecure("verify-signature", "--version", "2", "--keyfile", public_file, args.signed)
        except subprocess.CalledProcessError:
            args.signed.unlink(missing_ok=True)
            sys.exit("signing failed")

    der = key.public_key().public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)
    print(f"version:        {args.version}")
    print(f"image SHA-256:  {hashlib.sha256(args.signed.read_bytes()).hexdigest()}")
    print(f"public key:     SHA256:{hashlib.sha256(der).hexdigest()}")


if __name__ == "__main__":
    main()
