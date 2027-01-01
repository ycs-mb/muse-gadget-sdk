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


"""Tell the CGotchi where its dictaphone notes go, over USB (components/muse/DICTAPHONE.md).

    python3 tools/muse/note_setup.py --url https://NAME.local:8443/notes \\
        --token-file token.txt --cert cert.pem     set the receiver up
    python3 tools/muse/note_setup.py --check        how the notes are doing
    python3 tools/muse/note_setup.py --forget       forget the receiver; notes are kept

The token is read from a file, or from the terminal without showing it, so that
it isn't left in the shell's history. It's never printed. Needs pyserial.
"""
import argparse
import base64
import binascii
import getpass
import re
import sys
import time

import chat

URL_MAX = 127       # muse_settings.h
TOKEN_MAX = 127
CERT_MAX = 1535
CERT_LINE = 500     # of the certificate per command; the board takes 600 bytes over Bluetooth, 1024 here

STATES = {
    "idle": "nothing left to send",
    "not set up": "no receiver is set up",
    "sending": "sending",
    "no wifi": "waiting for Wi-Fi",
    "unreachable": "the receiver doesn't answer, isn't on the home network, or has another certificate than the one given",
    "denied": "the receiver doesn't take the token",
    "refused": "the receiver won't take a note",
    "stuck": "the receiver has a note that the board can't delete; the board tries again",
}


def check_url(url):
    if not re.fullmatch(r"https://[!-~]+", url):
        raise chat.BoardError("The URL must start with https:// and have no spaces.")
    if len(url) > URL_MAX:
        raise chat.BoardError(f"The URL is over {URL_MAX} characters.")
    return url


def check_token(token):
    token = token.strip()
    if not re.fullmatch(r"[!-~]+", token):
        raise chat.BoardError("The token must be one line of plain characters without spaces.")
    if len(token) > TOKEN_MAX:
        raise chat.BoardError(f"The token is over {TOKEN_MAX} characters.")
    return token


def cert_base64(pem):
    """The base64 of the one certificate in a PEM file."""
    if "PRIVATE KEY" in pem:
        raise chat.BoardError("That file holds a private key. Pass the certificate alone: the key stays on the Mac.")
    found = re.findall(r"-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----", pem, re.S)
    if len(found) != 1:
        raise chat.BoardError(f"Expected one certificate in the file, found {len(found)}.")
    text = "".join(found[0].split())
    try:
        base64.b64decode(text, validate=True)
    except binascii.Error:
        raise chat.BoardError("The certificate is damaged.")
    if len(text) > CERT_MAX:
        raise chat.BoardError("The certificate is too big for the device. An EC P-256 one fits (see DICTAPHONE.md).")
    return text


def commands(url, token, cert):
    """What to type into the board. The URL is last: it puts all three into use."""
    lines = [("note.cert+=" if i else "note.cert=") + cert[i:i + CERT_LINE] for i in range(0, len(cert), CERT_LINE)]
    return lines + ["note.token=" + token, "note.url=" + url]


def send(board, line):
    """Types one command and makes sure the board took it."""
    name = line.split("=")[0]
    board.write_line(line)
    status = board.status()
    if status is None:
        raise chat.BoardError("The board doesn't answer.")
    last = status["device"]["last"]
    if last == f"{name}: error: unknown command or bad value":
        raise chat.BoardError("The firmware on the board has no dictaphone yet.")
    if last != f"{name}: ok":
        raise chat.BoardError(f"The board didn't take it ({last}).")


def notes(board):
    """The board's "@notes" line as a dict."""
    board.write_line("notes")
    f = board.frame(time.monotonic() + 3.0, "@notes")
    if f is None:
        raise chat.BoardError("The board doesn't answer, or its firmware has no dictaphone yet.")
    return f


def describe(f):
    if not f["storage"]:
        return "The board has no place for notes."
    partial = f" {f['partial']} of them incomplete," if f["partial"] else ""
    return (f"{f['waiting']} notes waiting ({f['waiting_ms'] / 60000:.1f} min),{partial} storage {f['used_pct']}% full, "
            f"{f['delivered']} delivered since it started. Now: {STATES.get(f['send'], f['send'])}.")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port")
    ap.add_argument("--url", help="where notes are posted, https://...")
    ap.add_argument("--token-file", help="file with the receiver's bearer token; asked for if left out")
    ap.add_argument("--cert", help="the receiver's certificate, PEM")
    ap.add_argument("--check", action="store_true", help="print how the notes are doing and stop")
    ap.add_argument("--forget", action="store_true", help="forget the receiver, its token and certificate")
    args = ap.parse_args()
    if not (args.check or args.forget) and not (args.url and args.cert):
        ap.error("pass --url and --cert, or --check, or --forget")
    try:
        if args.check:
            lines = []
        elif args.forget:
            lines = ["note.url="]
        else:
            with open(args.cert, encoding="ascii", errors="replace") as f:
                cert = cert_base64(f.read())
            if args.token_file:
                with open(args.token_file, encoding="utf-8") as f:
                    token = f.read()
            else:
                token = getpass.getpass("Receiver's token: ")
            lines = commands(check_url(args.url), check_token(token), cert)
        with chat.Board(args.port or chat.pick_port()) as board:
            for line in lines:
                send(board, line)
            if args.forget:
                print("Forgotten. Notes stay on the board.")
            elif lines:
                print("Set up.")
            print(describe(notes(board)))
    except (chat.BoardError, OSError) as e:
        sys.exit(str(e))


if __name__ == "__main__":
    main()
