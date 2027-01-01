<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# Dictaphone mode

The CGotchi records notes of up to 5 minutes and sends each one to a receiver
on the home network when it's done. Nothing goes to Muse. If the receiver is
out of reach, notes wait in flash and go later, oldest first.

## Sending a note

One HTTPS request per note, to the URL that was set up:

```
POST <note.url>
Authorization: Bearer <note.token>
Content-Type: audio/ogg
Content-Length: <bytes>
X-Note-Id: <32 lowercase hex digits>
X-Note-Duration-Ms: <length of the recording>
X-Note-Timestamp: <when the recording started, Unix seconds>
X-Note-Partial: 1

<an Ogg Opus file: mono, 16 kHz input, about 16 kbit/s, up to about 700 KB>
```

`X-Note-Timestamp` is left out if the device hadn't set its clock yet, so the
receiver uses the time the note came.

`X-Note-Partial` is there only if some of the recording is missing: it was cut
short by a restart, the microphone, encoder or flash failed, or the device
couldn't keep up. What is there plays, and the duration is that of what is
there. Such a file may have no end-of-stream page. Don't treat it as all that
was said: keep the mark with the transcript. Audio that the microphone's driver
drops before the recorder sees it isn't noticed, and so isn't marked.

The receiver answers once the note is safely stored:

```
201 Created
{"status": "saved", "note_id": "<the same X-Note-Id>"}
```

Only the status code and `note_id` matter to the device, and the answer must fit
in 512 bytes.

| Answer | The device |
|---|---|
| 200 or 201, and `note_id` is the note's | deletes the note |
| 401 or 403 | keeps every note, says to check the token, and waits |
| 400, 404, 405, 409, 410, 411, 413, 415 or 422 | keeps the note and goes on to the next; tries this one again later |
| anything else, or no answer | keeps the note and waits |

A wait starts at 15 seconds and doubles up to 10 minutes. A new note, Wi-Fi
coming back or the screen waking ends it. Each step of a request may take the
receiver 10 seconds.

Read the whole note before answering, also to say no: if the receiver hangs up
halfway, its answer may be lost and the screen says it's unreachable.

The same note can come twice: the answer may get lost after the note was
stored. The receiver must answer a repeated ID with 200 and the same `note_id`, and
not store it again, also after the note was transcribed and its audio deleted.

A delivered note that the flash won't delete isn't sent again. It stays on the
count of waiting notes, and deleting it is tried again at each of these waits;
only after a restart does the receiver see it a second time.

`tests/test_muse_notes.py` runs the firmware's side of this against the receiver
in `tools/dictaphone-receiver` if that is there, or against the one that
`DICTAPHONE_RECEIVER` names.

## Who the device trusts

The receiver has its own certificate, made on the Mac, and the device is given
a copy. It accepts that certificate and no other, whatever name or address it
was reached by, so the token and the notes can't go to another machine on a
strange network. It also calls only private addresses (10/8, 172.16/12,
192.168/16, link-local, and IPv6's fc00::/7 and fe80::/10), so a URL that leads
out of the home network sends nothing. That check looks the name up once, and
the connection looks it up again, so it's there for mistakes; what keeps the
notes from another machine is the certificate. An EC P-256 key keeps the
handshake quick:

```sh
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes \
  -days 3650 -subj /CN=cgotchi-notes -keyout key.pem -out cert.pem
```

Use the Mac's `.local` name in the URL, so a new address from the router
changes nothing: `https://<name>.local:8443/notes`.

## Setting it up

The address, token and certificate are kept in the device's settings (NVS).
They are never part of a build or a release. With the device on a USB cable:

```sh
python3 tools/muse/note_setup.py --url https://<name>.local:8443/notes \
  --token-file token.txt --cert cert.pem
```

`--check` instead prints how the notes are doing and what the last try came to,
and `--forget` forgets the receiver but keeps the notes.

The same settings can be written over phone setup Bluetooth: `note.url=`,
`note.token=`, then `note.cert=` and `note.cert+=` with the certificate's
base64 in pieces. `note.url=` comes last: it saves all three in one piece and
puts them into use, so a change that is cut short, or can't be saved, leaves
the receiver as it was. What isn't given keeps its value. Pieces already typed
stay in RAM until a restart or the next `note.url=`, which would save them too,
so after an interrupted try start again from `note.cert=`. An empty `note.url=`
forgets all three.

## Storage

Notes live in a 4 MB flash partition, `notes`, that no earlier firmware used:
about 30 minutes of speech. A device updated over Wi-Fi keeps its old partition
table, so the firmware claims the same 4 MB itself when the table has no
`notes`. When it's full, the oldest note makes room for the new one; the screen
warns first. That happens only once the new note is kept: until then, what has
no free room in flash waits in PSRAM, so cancelling never costs another note. A
restart during such a recording loses the part that was waiting. Saving a
5-minute note over older ones takes the flash some seconds.

Notes aren't encrypted in flash, and a delivered note's audio stays there until
later ones overwrite it.
