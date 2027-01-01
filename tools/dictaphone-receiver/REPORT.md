# CGOTCHI-22B/22C local build report — 2027-01-01

Built in `~/workspace/cgotchi-muse/dictaphone-receiver/`. No Mac install, no push, no secrets.

## Original build

- receiver.py: token auth, POST /notes dedup/atomic/ack, 2MB cap, /health, optional TLS.
- transcribe_digest.py: whisper/faster-whisper if present else PENDING; delete audio only after transcript.
- install.sh + LaunchAgent template for limited sheldon user (token generated on Mac, 600).
- Tests PASS: save/dedup/401/413/bad-ID/health + digest-pending-keeps-audio.
- Notion 22B/22C updated.

## Review fixes (cgotchi22-opencode-review.md findings 1–7) — 2027-01-01

1. **ACK schema:** 201/200/409 responses all carry both `id` (firmware) and
   `note_id`; duplicate returns the same matching id.
2. **Recording metadata:** `X-Note-Timestamp` (epoch; `X-Note-Recorded-At`
   ISO-8601 also accepted), `X-Note-Duration-Ms` and `X-Note-Partial` are
   validated and stored in sidecar + ledger; recording day buckets the note,
   unset/implausible clock falls back to receipt day with raw value kept.
3. **HTTPS by default:** install.sh generates a self-signed cert (SAN
   `<host>.local`/`localhost`/`127.0.0.1`, key 600, never regenerated over an
   existing pair), migrates/creates config to port 8443 without rotating the
   token, and health-checks `https://127.0.0.1:8443/health` via
   `curl --cacert`, failing the install on error. Receiver refuses
   non-loopback binds without TLS and refuses partial TLS config (one of
   cert/key) instead of falling back to HTTP.
4. **Durable dedup:** new `note_ledger.py` — fsync-committed, flock-guarded
   ledger (`ledger.json`) with sha256 + processing state per note id,
   surviving transcription/audio deletion. Retry after cleanup → 200
   duplicate; same id with different bytes → 409; check-and-commit serialised
   under the lock (concurrent retries tested); pre-ledger audio backfilled.
5. **Supervised worker:** `com.sheldon.dictaphone-worker.plist.template`
   (RunAtLoad + KeepAlive, `--watch` polling) installed alongside the receiver
   by install.sh. Worker transcribes, writes digest + `outbox.jsonl` (one
   JSON line per note for side-chat posting, deduped by note id; poster must
   dedupe by `note_id` too), partial recordings marked in both.
6. **Durable transactions:** ACK only after audio + metadata + ledger fsync
   commit (private temp, atomic replace, directory fsync). Transcript
   persisted in ledger before digest/outbox appends (both fsync'd, idempotent
   by note-id marker/line); audio deleted only after ledger `done`;
   crash-after-done leftover audio cleaned without duplicates; fresh private
   temp dir per transcription (no stale `.txt`).
7. **Bounds/privacy:** constant-time `hmac.compare_digest` auth, health is
   `{"status":"ok"}` only, `fullmatch` id validation, bounded concurrent
   uploads (503 when saturated), socket + TLS-handshake deadlines (handshake
   in worker thread), `umask 077`, 700 dirs / 600 files throughout install
   and runtime.

Files: `receiver.py`, `transcribe_digest.py`, `note_ledger.py` (new),
`install.sh`, `com.sheldon.dictaphone-receiver.plist.template`,
`com.sheldon.dictaphone-worker.plist.template` (new), `tests/test_receiver.py`,
`README.md`, `REPORT.md`.

Tests: `python3 tests/test_receiver.py` — **ALL TESTS PASS** (receiver,
digest/outbox/ledger, digest-pending, TLS refusal + live HTTPS via cacert,
install/templates, concurrent retries, simulated install with fake HOME and
stubbed launchctl/curl verifying cert/config 8443/both plists/cacert health
args/token not printed/re-install keeps token+cert).

Not done (by instruction): no Mac install, no push/PR update, no secrets
generated outside test temp dirs. Remaining gates: Yash approval to install on
Mac; provision cert + token to Duet firmware config (never via Notion/chat);
side-chat poster consuming `outbox.jsonl`; real Ogg Opus + ESP32 HTTPS
integration test.
