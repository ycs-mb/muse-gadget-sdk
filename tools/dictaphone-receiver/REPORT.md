# CGOTCHI-22B/22C local build report — 2027-01-01

Built in `~/workspace/cgotchi-muse/dictaphone-receiver/`. No Mac install, no push, no secrets.

- receiver.py: token auth, POST /notes dedup/atomic/ack, 2MB cap, /health, optional TLS.
- transcribe_digest.py: whisper/faster-whisper if present else PENDING; delete audio only after transcript.
- install.sh + LaunchAgent template for limited sheldon user (token generated on Mac, 600).
- Tests PASS: save/dedup/401/413/bad-ID/health + digest-pending-keeps-audio.
- Notion 22B/22C updated.
Next gate: Yash approval to install on Mac; then token to Duet firmware config (never via Notion/chat).
