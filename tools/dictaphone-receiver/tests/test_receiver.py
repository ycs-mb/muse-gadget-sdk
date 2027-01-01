import json, os, subprocess, sys, tempfile, time, urllib.request, urllib.error
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent

def req(port, path, body=None, headers=None, method=None):
    r = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=body,
                               headers=headers or {}, method=method or ("POST" if body else "GET"))
    try:
        with urllib.request.urlopen(r, timeout=5) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())

def main():
    with tempfile.TemporaryDirectory() as td:
        env = {**os.environ, "DICTAPHONE_TOKEN": "test-token-not-secret",
               "DICTAPHONE_DIR": td, "DICTAPHONE_PORT": "18765", "DICTAPHONE_HOST": "127.0.0.1",
               "DICTAPHONE_MAX_BYTES": "1024"}
        p = subprocess.Popen([sys.executable, str(ROOT/"receiver.py")], env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            for _ in range(50):
                try:
                    s, b = req(18765, "/health"); break
                except Exception: time.sleep(0.1)
            assert s == 200 and b["status"] == "ok", b
            auth = {"Authorization": "Bearer test-token-not-secret", "X-Note-Id": "note-001"}
            s, b = req(18765, "/notes", b"fake-opus-audio", auth)
            assert s == 201 and b["status"] == "saved", b
            s, b = req(18765, "/notes", b"fake-opus-audio", auth)  # dedup
            assert s == 200 and b["status"] == "duplicate", b
            files = list(Path(td).glob("*/*.opus")); assert len(files) == 1, files
            assert files[0].read_bytes() == b"fake-opus-audio"
            s, _ = req(18765, "/notes", b"x", {"X-Note-Id": "note-002"})  # no auth
            assert s == 401, s
            s, _ = req(18765, "/notes", b"x"*2048, {**auth, "X-Note-Id": "note-003"})
            assert s == 413, s
            s, _ = req(18765, "/notes", b"x", {**auth, "X-Note-Id": "../evil"})
            assert s == 400, s
            s, b = req(18765, "/health"); assert b["notes"] == 1, b
            print("receiver tests PASS")
        finally:
            p.terminate(); p.wait(timeout=5)
    # digest: no transcriber -> pending, audio kept
    with tempfile.TemporaryDirectory() as td:
        notes = Path(td)/"notes"/"2027-01-01"; notes.mkdir(parents=True)
        (notes/"n1.opus").write_bytes(b"audio")
        env = {**os.environ, "PATH": "/usr/bin:/bin", "DICTAPHONE_DIR": str(Path(td)/"notes"),
               "DICTAPHONE_DIGEST_DIR": str(Path(td)/"digest")}
        env.pop("WHISPER_CMD", None)
        r = subprocess.run([sys.executable, str(ROOT/"transcribe_digest.py")],
                           env=env, capture_output=True, text=True)
        assert "PENDING" in r.stdout, r.stdout + r.stderr
        assert (notes/"n1.opus").exists(), "audio must be kept when pending"
        print("digest pending test PASS")

if __name__ == "__main__":
    main()
