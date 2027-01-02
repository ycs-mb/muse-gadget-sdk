import json, os, plistlib, ssl, subprocess, sys, tempfile, time
import urllib.request, urllib.error
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOKEN = "test-token-not-secret"


def base_env(**over):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith("DICTAPHONE_") and k != "WHISPER_CMD"}
    env.update(over)
    return env


def req(port, path, body=None, headers=None, scheme="http", ctx=None):
    r = urllib.request.Request(f"{scheme}://127.0.0.1:{port}{path}", data=body,
                               headers=headers or {},
                               method="POST" if body is not None else "GET")
    try:
        with urllib.request.urlopen(r, timeout=5, context=ctx) as resp:
            return resp.status, json.loads(resp.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def start_receiver(env, port, scheme="http", ctx=None):
    p = subprocess.Popen([sys.executable, str(ROOT / "receiver.py")], env=env,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    for _ in range(50):
        if p.poll() is not None:
            raise AssertionError(f"receiver exited early: {p.stdout.read()}")
        try:
            s, b = req(port, "/health", scheme=scheme, ctx=ctx)
            if s == 200:
                return p, b
        except Exception:
            time.sleep(0.1)
    p.terminate()
    raise AssertionError("receiver did not become healthy")


def run_digest(env):
    r = subprocess.run([sys.executable, str(ROOT / "transcribe_digest.py")],
                       env=env, capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stdout + r.stderr
    return r.stdout


def test_receiver_and_digest():
    with tempfile.TemporaryDirectory() as td:
        notes = Path(td) / "notes"
        digest = Path(td) / "digest"
        env = base_env(DICTAPHONE_TOKEN=TOKEN, DICTAPHONE_DIR=str(notes),
                       DICTAPHONE_PORT="18765", DICTAPHONE_HOST="127.0.0.1",
                       DICTAPHONE_MAX_BYTES="1024")
        p, health = start_receiver(env, 18765)
        try:
            # Finding 7: health is minimal, no note count.
            assert health == {"status": "ok"}, health
            auth = {"Authorization": f"Bearer {TOKEN}", "X-Note-Id": "note-001",
                    # 2026-12-30T10:00:00Z — delayed upload, bucketed by recording day
                    "X-Note-Timestamp": "1798624800",
                    "X-Note-Duration-Ms": "42000", "X-Note-Partial": "1"}
            s, b = req(18765, "/notes", b"fake-opus-audio", auth)
            # Finding 1: ack carries BOTH id (firmware) and note_id.
            assert s == 201 and b["status"] == "saved", b
            assert b["id"] == "note-001" and b["note_id"] == "note-001", b
            s, b = req(18765, "/notes", b"fake-opus-audio", auth)  # dedup retry
            assert s == 200 and b["status"] == "duplicate", b
            assert b["id"] == "note-001" and b["note_id"] == "note-001", b
            # Finding 4: same id, different bytes -> 409 conflict.
            s, b = req(18765, "/notes", b"different-bytes", auth)
            assert s == 409 and b["id"] == "note-001" and b["note_id"] == "note-001", b
            files = list(notes.glob("*/*.opus"))
            assert len(files) == 1 and files[0].read_bytes() == b"fake-opus-audio", files
            assert files[0].parent.name == "2026-12-30", files  # recording day, not receipt
            # Finding 2: timestamp/duration/partial stored in meta + ledger.
            meta = json.loads(files[0].with_suffix(".json").read_text())
            assert meta["timestamp"] == 1798624800, meta
            assert meta["recorded_at"].startswith("2026-12-30T10:00:00"), meta
            assert meta["duration_ms"] == 42000 and meta["partial"] is True, meta
            ledger = json.loads((notes / "ledger.json").read_text())
            assert ledger["note-001"]["state"] == "received", ledger
            assert ledger["note-001"]["duration_ms"] == 42000, ledger
            assert ledger["note-001"]["partial"] is True, ledger
            # Auth / limits / validation.
            s, _ = req(18765, "/notes", b"x", {"X-Note-Id": "note-002"})
            assert s == 401, s
            s, _ = req(18765, "/notes", b"x" * 2048, {**auth, "X-Note-Id": "note-003"})
            assert s == 413, s
            s, _ = req(18765, "/notes", b"x", {**auth, "X-Note-Id": "../evil"})
            assert s == 400, s
            s, _ = req(18765, "/notes", b"x", {**auth, "X-Note-Id": "note-004",
                                               "X-Note-Duration-Ms": "soon"})
            assert s == 400, s
            s, _ = req(18765, "/notes", b"x", {**auth, "X-Note-Id": "note-004",
                                               "X-Note-Partial": "maybe"})
            assert s == 400, s
            # ISO-8601 X-Note-Recorded-At (firmware header) also accepted.
            s, b = req(18765, "/notes", b"second-note",
                       {"Authorization": f"Bearer {TOKEN}", "X-Note-Id": "note-005",
                        "X-Note-Recorded-At": "2026-12-31T09:30:00Z",
                        "X-Note-Duration-Ms": "5000"})
            assert s == 201 and b["id"] == "note-005", b
            assert (notes / "2026-12-31" / "note-005.opus").exists()
            print("receiver tests PASS")

            # Findings 5/6: digest idempotent, outbox, partial marked, fsync'd
            # ledger state, audio deleted only after commit. Stub transcriber.
            stub = Path(td) / "stub_whisper.py"
            stub.write_text(
                "import sys\nfrom pathlib import Path\n"
                "audio = Path(sys.argv[1]); out = Path(sys.argv[sys.argv.index('--output_dir')+1])\n"
                "(out / (audio.stem + '.txt')).write_text('hello transcript ' + audio.stem)\n")
            denv = base_env(DICTAPHONE_DIR=str(notes), DICTAPHONE_DIGEST_DIR=str(digest),
                            WHISPER_CMD=f"{sys.executable} {stub}")
            out = run_digest(denv)
            assert "note-001" in out and "note-005" in out, out
            assert not list(notes.glob("*/*.opus")), "audio deleted after transcript commit"
            assert not list(notes.glob("*/.transcribe-out")), "no shared transcribe dir left"
            d1 = (digest / "2026-12-30.md").read_text()
            assert d1.count("<!-- note:note-001 -->") == 1, d1
            assert "hello transcript note-001" in d1 and "Partial recording" in d1, d1
            outbox_lines = (digest / "outbox.jsonl").read_text().strip().splitlines()
            records = [json.loads(l) for l in outbox_lines]
            assert [r["note_id"] for r in records] == ["note-001", "note-005"], records
            assert records[0]["partial"] is True and records[0]["duration_ms"] == 42000, records
            assert records[1]["partial"] is False, records
            ledger = json.loads((notes / "ledger.json").read_text())
            assert ledger["note-001"]["state"] == "done", ledger
            assert ledger["note-001"]["transcript"] == "hello transcript note-001", ledger

            # Re-run digest: no duplicate entry or outbox line.
            run_digest(denv)
            assert (digest / "2026-12-30.md").read_text().count("note-001") == \
                d1.count("note-001")
            assert len((digest / "outbox.jsonl").read_text().strip().splitlines()) == 2

            # Crash-after-done simulation: audio reappears, worker cleans it
            # without duplicating digest/outbox.
            leftover = notes / "2026-12-30" / "note-001.opus"
            leftover.write_bytes(b"fake-opus-audio")
            run_digest(denv)
            assert not leftover.exists()
            assert len((digest / "outbox.jsonl").read_text().strip().splitlines()) == 2

            # Finding 4: retry AFTER transcription/audio deletion is a
            # duplicate (200, both ids), not a recreated note; different
            # bytes still 409.
            s, b = req(18765, "/notes", b"fake-opus-audio", auth)
            assert s == 200 and b["status"] == "duplicate", b
            assert b["id"] == "note-001" and b["note_id"] == "note-001", b
            assert not list(notes.glob("*/*.opus")), "duplicate must not recreate audio"
            s, b = req(18765, "/notes", b"tampered", auth)
            assert s == 409, b
            print("digest/outbox/ledger tests PASS")
        finally:
            p.terminate(); p.wait(timeout=5)


def test_digest_pending():
    with tempfile.TemporaryDirectory() as td:
        notes = Path(td) / "notes" / "2027-01-01"
        notes.mkdir(parents=True)
        (notes / "n1.opus").write_bytes(b"audio")
        env = base_env(PATH="/usr/bin:/bin", DICTAPHONE_DIR=str(Path(td) / "notes"),
                       DICTAPHONE_DIGEST_DIR=str(Path(td) / "digest"))
        out = run_digest(env)
        assert "PENDING" in out, out
        assert (notes / "n1.opus").exists(), "audio must be kept when pending"
        print("digest pending test PASS")


def expect_refusal(env, needle):
    r = subprocess.run([sys.executable, str(ROOT / "receiver.py")], env=env,
                       capture_output=True, text=True, timeout=10)
    assert r.returncode != 0, r.stdout + r.stderr
    assert needle in (r.stdout + r.stderr), r.stdout + r.stderr


def test_tls_rules_and_https():
    with tempfile.TemporaryDirectory() as td:
        # Finding 3: non-loopback without TLS refused; partial TLS refused.
        expect_refusal(base_env(DICTAPHONE_TOKEN=TOKEN, DICTAPHONE_DIR=td,
                                DICTAPHONE_HOST="0.0.0.0", DICTAPHONE_PORT="18766"),
                       "refusing cleartext")
        expect_refusal(base_env(DICTAPHONE_TOKEN=TOKEN, DICTAPHONE_DIR=td,
                                DICTAPHONE_HOST="127.0.0.1", DICTAPHONE_PORT="18766",
                                DICTAPHONE_TLS_CERT="/nonexistent/cert.pem"),
                       "partial TLS")
        # Self-signed cert like install.sh generates; HTTPS health via cacert.
        cert, key = Path(td) / "cert.pem", Path(td) / "key.pem"
        cnf = Path(td) / "openssl.cnf"
        cnf.write_text("[req]\ndistinguished_name=dn\nx509_extensions=v3\nprompt=no\n"
                       "[dn]\nCN=localhost\n[v3]\n"
                       "subjectAltName=DNS:localhost,IP:127.0.0.1\n"
                       "basicConstraints=critical,CA:FALSE\n"
                       "keyUsage=critical,digitalSignature,keyEncipherment\n"
                       "extendedKeyUsage=serverAuth\n")
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-keyout", str(key), "-out", str(cert), "-days", "3650",
                        "-config", str(cnf)], check=True, capture_output=True)
        env = base_env(DICTAPHONE_TOKEN=TOKEN, DICTAPHONE_DIR=str(Path(td) / "notes"),
                       DICTAPHONE_HOST="0.0.0.0", DICTAPHONE_PORT="18767",
                       DICTAPHONE_TLS_CERT=str(cert), DICTAPHONE_TLS_KEY=str(key))
        ctx = ssl.create_default_context(cafile=str(cert))
        p, health = start_receiver(env, 18767, scheme="https", ctx=ctx)
        try:
            assert health == {"status": "ok"}, health
            s, b = req(18767, "/notes", b"tls-note",
                       {"Authorization": f"Bearer {TOKEN}", "X-Note-Id": "tls-001"},
                       scheme="https", ctx=ctx)
            assert s == 201 and b["id"] == "tls-001" and b["note_id"] == "tls-001", b
        finally:
            p.terminate(); p.wait(timeout=5)
        print("TLS refusal + HTTPS tests PASS")


def test_install_and_templates():
    install = (ROOT / "install.sh").read_text()
    subprocess.run(["bash", "-n", str(ROOT / "install.sh")], check=True)
    for needle in ("8443", "openssl req -x509", "health.sh",
                   "dictaphone-$name", "for name in worker receiver",
                   "note_ledger.py", "chmod 600"):
        assert needle in install, needle
    health = (ROOT / "health.sh").read_text()
    subprocess.run(["bash", "-n", str(ROOT / "health.sh")], check=True)
    assert "--cacert" in health and "http://" not in install + health, "health check must not be cleartext"
    assert len(list(ROOT.glob("*.plist.template"))) == 2, "one template per service"
    for name, label in (("receiver", "com.cgotchi.dictaphone-receiver"),
                        ("worker", "com.cgotchi.dictaphone-worker")):
        raw = (ROOT / f"com.cgotchi.dictaphone-{name}.plist.template").read_bytes()
        # plistlib keeps the last of two equal keys without a word, so a merge that
        # leaves a key twice must be caught in the XML.
        for d in ET.fromstring(raw).iter("dict"):
            keys = [k.text for k in d.findall("key")]
            assert len(keys) == len(set(keys)), f"{name} template has a key twice: {keys}"
        plist = plistlib.loads(raw.replace(b"__HOME__", b"/Users/someone"))
        assert plist["Label"] == label, plist
        assert plist["RunAtLoad"] is True and plist["KeepAlive"] is True, plist
    worker = plistlib.loads((ROOT / "com.cgotchi.dictaphone-worker.plist.template")
                            .read_bytes().replace(b"__HOME__", b"/Users/someone"))
    assert "--watch" in worker["ProgramArguments"], worker
    # launchd's default PATH has no Homebrew folder; without it the worker can't
    # find whisper, or the ffmpeg that whisper calls.
    path = worker["EnvironmentVariables"].get("PATH", "").split(":")
    for folder in ("/opt/homebrew/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin"):
        assert folder in path, f"worker PATH lacks {folder}: {path}"
    # Finding 7: constant-time auth compare.
    assert "hmac.compare_digest" in (ROOT / "receiver.py").read_text()
    print("install/template tests PASS")


def test_concurrent_retries():
    import threading
    with tempfile.TemporaryDirectory() as td:
        notes = Path(td) / "notes"
        env = base_env(DICTAPHONE_TOKEN=TOKEN, DICTAPHONE_DIR=str(notes),
                       DICTAPHONE_PORT="18768", DICTAPHONE_HOST="127.0.0.1")
        p, _ = start_receiver(env, 18768)
        try:
            results = []
            def post(body):
                results.append(req(18768, "/notes", body,
                                   {"Authorization": f"Bearer {TOKEN}",
                                    "X-Note-Id": "race-001"})[0])
            threads = [threading.Thread(target=post, args=(b"same-bytes",))
                       for _ in range(8)]
            [t.start() for t in threads]
            [t.join() for t in threads]
            assert sorted(results) == [200] * 7 + [201], results
            assert len(list(notes.glob("*/*.opus"))) == 1
            results.clear()
            threads = [threading.Thread(target=post, args=(b"other-bytes",))
                       for _ in range(4)]
            [t.start() for t in threads]
            [t.join() for t in threads]
            assert sorted(results) == [409] * 4, results
            print("concurrent retry tests PASS")
        finally:
            p.terminate(); p.wait(timeout=5)


def test_install_simulated():
    """Run install.sh against a fake HOME with stubbed launchctl/curl."""
    with tempfile.TemporaryDirectory() as td:
        home = Path(td) / "home"
        stub_bin = Path(td) / "bin"
        stub_bin.mkdir(parents=True)
        curl_log = Path(td) / "curl-args.txt"
        (stub_bin / "launchctl").write_text("#!/bin/sh\nexit 0\n")
        (stub_bin / "curl").write_text(
            f"#!/bin/sh\necho \"$@\" >> {curl_log}\necho '{{\"status\":\"ok\"}}'\n")
        (stub_bin / "pgrep").write_text("#!/bin/sh\nexit 0\n")
        for f in ("launchctl", "curl", "pgrep"):
            os.chmod(stub_bin / f, 0o755)
        env = base_env(HOME=str(home),
                       PATH=f"{stub_bin}:{os.environ['PATH']}")
        r = subprocess.run(["bash", str(ROOT / "install.sh")], env=env,
                           capture_output=True, text=True, timeout=120)
        assert r.returncode == 0, r.stdout + r.stderr
        cfg = json.loads((home / ".config/dictaphone/config.json").read_text())
        assert cfg["port"] == 8443 and cfg["host"] == "0.0.0.0", cfg
        assert cfg["digest_dir"] == str(home / "CGotchiNotes"), cfg
        assert cfg["dir"] == str(home / "CGotchiNotes/incoming"), cfg
        assert Path(cfg["tls_cert"]).exists() and Path(cfg["tls_key"]).exists(), cfg
        assert oct(Path(cfg["tls_key"]).stat().st_mode)[-3:] == "600"
        assert oct((home / ".config/dictaphone/config.json").stat().st_mode)[-3:] == "600"
        assert cfg["token"] and cfg["token"] not in r.stdout, "token must not be printed"
        for name in ("receiver", "worker"):
            plist = home / f"Library/LaunchAgents/com.cgotchi.dictaphone-{name}.plist"
            assert plist.exists(), plist
            assert plistlib.loads(plist.read_bytes())["KeepAlive"] is True
        assert (home / "dictaphone-receiver/note_ledger.py").exists()
        curl_args = curl_log.read_text()
        assert "--cacert" in curl_args and "https://127.0.0.1:8443/health" in curl_args, curl_args
        # Re-install: token and cert are kept, not rotated.
        cert_before = Path(cfg["tls_cert"]).read_bytes()
        r = subprocess.run(["bash", str(ROOT / "install.sh")], env=env,
                           capture_output=True, text=True, timeout=120)
        assert r.returncode == 0, r.stdout + r.stderr
        cfg2 = json.loads((home / ".config/dictaphone/config.json").read_text())
        assert cfg2["token"] == cfg["token"]
        assert Path(cfg2["tls_cert"]).read_bytes() == cert_before
        print("simulated install tests PASS")


def main():
    test_receiver_and_digest()
    test_digest_pending()
    test_tls_rules_and_https()
    test_install_and_templates()
    test_concurrent_retries()
    test_install_simulated()
    print("ALL TESTS PASS")


if __name__ == "__main__":
    main()
