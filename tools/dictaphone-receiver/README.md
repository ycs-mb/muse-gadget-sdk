# Dictaphone receiver (CGOTCHI-22B/22C)

Receives the CGotchi's voice notes on a Mac and transcribes them there. It runs
in the account that installs it. HTTPS by default on port **8443**; an existing
config keeps its port.

Transcripts are in `~/CGotchiNotes`, one `YYYY-MM-DD.md` per day. The folder is
not in Documents, Desktop or Downloads, because macOS keeps background services
out of those. Audio that waits for transcription is in `~/CGotchiNotes/incoming`.
Both services start when the account signs in, not before.

## Moving it from another account on the same Mac

In Terminal, in the account that should have the notes, signed in on the Mac's
screen, and without `sudo` (it asks for the Mac password itself):

    /usr/bin/python3 tools/dictaphone-receiver/move_from_account.py sheldon

- Stops the old receiver and worker, then copies config, token, certificate,
  ledger, transcripts, outbox and untranscribed audio, and runs `install.sh`.
  Port, token and certificate stay the same, so the Gotchi isn't set up again.
- If the new receiver doesn't pass its health check, or the move is interrupted,
  the old one is started again and the last lines say so.
- Nothing in the old account is moved or deleted. Its `receiver.py` and
  `transcribe_digest.py` are made unreadable (mode 000) and its two services
  disabled, so neither launchd nor a watchdog brings them back. To go back by
  hand, make them mode 700, then `launchctl enable` and `bootstrap` them.
- Running it again is safe: after a finished move it only checks the receiver,
  and after a cut-off one it starts over.

## Components

- `receiver.py` — stdlib HTTPS server.
  - `POST /notes` — `Authorization: Bearer <token>` (constant-time compare),
    `X-Note-Id`, Ogg Opus body, 2 MB default cap. Optional headers, all stored
    in the sidecar `.json` and the ledger:
    - `X-Note-Timestamp` — epoch seconds (`X-Note-Recorded-At` ISO-8601 also
      accepted). Validated UTC recording time decides the `YYYY-MM-DD` bucket,
      so delayed/offline uploads land on the recording day. Unset/implausible
      device clock (unparseable, year <2020 or >2100) falls back to receipt
      day; the raw value is still stored.
    - `X-Note-Duration-Ms` — non-negative integer (malformed → 400).
    - `X-Note-Partial` — `1/true/yes` or `0/false/no` (malformed → 400).
  - ACK JSON always carries **both** `id` and `note_id` (firmware requires
    `id`): `201 saved`, `200 duplicate`, `409` same id with different bytes.
  - `GET /health` → `{"status":"ok"}` only (no counts).
  - TLS required for any non-loopback bind; cleartext is loopback-only dev.
    Exactly one of `tls_cert`/`tls_key` is a fatal config error, never a
    silent HTTP fallback. Refuses to start without a token.
  - ACK only after audio + metadata + ledger entry are fsync-committed
    (private temp, atomic replace, directory fsync). Bounded concurrent
    uploads, socket/handshake deadlines, private (700/600) dirs and files.
- `note_ledger.py` — durable dedup/processing ledger (`<notes>/ledger.json`),
  shared by receiver and worker under a cross-process file lock. Records
  sha256, metadata and state (`received → processing → transcribed → done`)
  per note id and **survives transcription and audio deletion**: a retry after
  cleanup is a `200 duplicate`, different bytes are a `409`, never a recreated
  note or duplicate transcript. Pre-ledger audio files are backfilled.
- `transcribe_digest.py` — worker. One pass, or `--watch` polling (default
  15 s) under its LaunchAgent. Transcribes via local `whisper`/`faster-whisper`
  (or `WHISPER_CMD`), looked up on the `PATH` set in its LaunchAgent
  (`/opt/homebrew/bin` first, where Homebrew puts `whisper` and the `ffmpeg` it
  calls), in a fresh private temp dir per note; persists the
  transcript in the ledger, then appends the digest entry (idempotent via a
  `<!-- note:<id> -->` marker, fsync'd) and one `outbox.jsonl` line (deduped
  by note id, fsync'd), marks the ledger `done`, and only then deletes audio.
  Crash at any point re-runs without duplicating digest/outbox; leftover audio
  for a `done` note is cleaned up. No transcriber / failure → PENDING, audio
  kept, attempts recorded in the ledger. Partial recordings are marked in the
  digest (`(partial)` + warning line) and `"partial": true` in the outbox.
  - **Outbox** (`<digest_dir>/outbox.jsonl`): one JSON line per note
    (`id`, `note_id`, `day`, `recorded_at`, `timestamp`, `duration_ms`,
    `partial`, `transcript`, `digest_file`, `queued_at`) for the side-chat
    poster, which must dedupe by `note_id` on its side as well.
- `install.sh` — any account, no admin, `umask 077`: copies the three Python
  files to `~/dictaphone-receiver`; generates a self-signed cert (SAN
  `<host>.local`, `localhost`, `127.0.0.1`; key 600) if missing and never
  regenerates an existing pair; creates/migrates
  `~/.config/dictaphone/config.json` (600) to HTTPS port 8443 without rotating
  an existing token; installs **both** LaunchAgents
  (`com.cgotchi.dictaphone-worker`, `com.cgotchi.dictaphone-receiver`,
  RunAtLoad + KeepAlive) and fails if either isn't running or `health.sh` gets
  no answer. Provision the generated cert to the Gotchi as its trust anchor and
  the token from the config manually — neither is printed or committed.
- `health.sh` — asks `/health` over HTTPS with `curl --cacert`, on the loopback
  address, under a name that the certificate has.
- `move_from_account.py` — see above.
- Tests: `python3 tests/test_receiver.py` — ack `id`+`note_id`, dedup, 409
  conflict (before and after transcription), header storage + recording-day
  bucketing, auth/limits/validation, minimal health, digest/outbox
  idempotency + partial marking + crash-after-done cleanup, digest-pending,
  TLS refusal (non-loopback cleartext, partial TLS), live HTTPS with cacert,
  concurrent retries, install/template checks, and a simulated install
  (fake HOME, stubbed launchctl/curl).
- `python3 tests/test_move.py` — the move between two throwaway homes, with a
  stand-in launchctl that really runs the services: a good move, a second run,
  an old copy that was down, a failed health check, a worker that crashes, a
  closed Terminal, a power cut, and refusals. Needs `openssl` and `pgrep`.

Firmware contract (22A/Duet): POST `https://<mac>.local:8443/notes`
immediately after recording with the headers above; delete the local note only
on a 201/200 ack whose `id` matches; queue + retry otherwise; note ID unique
per note; send `X-Note-Partial: 1` for recovered/partial recordings.
