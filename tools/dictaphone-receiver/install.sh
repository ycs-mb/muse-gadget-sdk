#!/bin/bash
# Install on Mac as limited 'sheldon' user. No admin. Run only after Yash approval.
set -euo pipefail
SRC="$(cd "$(dirname "$0")" && pwd)"
DEST="$HOME/dictaphone-receiver"
CFG_DIR="$HOME/.config/dictaphone"
mkdir -p "$DEST" "$CFG_DIR" "$HOME/SheldonExchange/notes" "$HOME/Library/LaunchAgents" "$HOME/Library/Logs"
cp "$SRC/receiver.py" "$SRC/transcribe_digest.py" "$DEST/"
if [ ! -f "$CFG_DIR/config.json" ]; then
  TOKEN="$(python3 -c 'import secrets; print(secrets.token_urlsafe(32))')"
  umask 077
  printf '{"token":"%s","dir":"%s/SheldonExchange/notes","port":8765}\n' "$TOKEN" "$HOME" > "$CFG_DIR/config.json"
  chmod 600 "$CFG_DIR/config.json"
  echo "Token generated in $CFG_DIR/config.json (600). Copy it to Gotchi config manually; never commit/print elsewhere."
else
  echo "Existing config kept."
fi
sed "s|__HOME__|$HOME|g" "$SRC/com.sheldon.dictaphone-receiver.plist.template" \
  > "$HOME/Library/LaunchAgents/com.sheldon.dictaphone-receiver.plist"
launchctl unload "$HOME/Library/LaunchAgents/com.sheldon.dictaphone-receiver.plist" 2>/dev/null || true
launchctl load "$HOME/Library/LaunchAgents/com.sheldon.dictaphone-receiver.plist"
sleep 1
curl -s http://127.0.0.1:8765/health; echo
echo "Installed. LAN: http://$(hostname).local:8765 (add TLS cert/key to config for HTTPS)."
