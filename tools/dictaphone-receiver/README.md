# Dictaphone receiver (CGOTCHI-22B/22C)

Local build only; **not installed on Mac yet** (needs Yash approval).

- `receiver.py` — stdlib server. `POST /notes` (Bearer token, `X-Note-Id`, raw Opus body),
  dedup by note ID, atomic save to `notes/YYYY-MM-DD/<id>.opus` + `.json` meta, ack JSON,
  2 MB default cap, `GET /health`. HTTPS when `tls_cert`/`tls_key` in config, else HTTP LAN-only.
  Refuses to start without token. Token via `DICTAPHONE_TOKEN` env or config file — never in code/git.
- `transcribe_digest.py` — lists notes, transcribes via local `whisper`/`faster-whisper`
  (or `WHISPER_CMD`), appends digest markdown per day, **deletes audio only after successful
  transcript**; otherwise PENDING and audio kept.
- `install.sh` — limited `sheldon` user, no admin: copies to `~/dictaphone-receiver`,
  generates token into `~/.config/dictaphone/config.json` (600), LaunchAgent, health check.
- Tests: `python3 tests/test_receiver.py` (fake client: save, dedup, 401, 413, bad ID, health, digest pending).

Firmware contract (22A/Duet): POST immediately after recording, delete on 201/200 ack,
queue+retry otherwise, note ID unique per note.
