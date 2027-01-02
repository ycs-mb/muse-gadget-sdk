"""move_from_account.py, run for real between two throwaway homes.

launchctl, sudo and whisper are stand-ins: the launchctl one starts the services
from their plists and restarts them, as KeepAlive does. Not covered here: macOS
itself, and two real accounts (both homes belong to whoever runs the test).
"""
import hashlib, json, os, shutil, signal, socket, ssl, stat, subprocess, sys, tempfile, time
import urllib.error, urllib.request
from contextlib import contextmanager
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOKEN = "test-token-not-secret"
SECRET_TEXT = "private words"

LAUNCHCTL = '''#!%(python)s
import json, os, plistlib, signal, subprocess, sys, time
from pathlib import Path
D = Path(%(state)r); D.mkdir(exist_ok=True)
def file(target): return D / target.replace("/", "+")
def supervise(plist, uid):
    p = plistlib.load(open(plist, "rb"))
    who = {"user": uid, "group": uid, "extra_groups": []} if os.geteuid() == 0 and uid else {}
    log = open(D / (p["Label"] + "-" + str(uid) + ".log"), "ab")
    child = None
    def stop(*a):
        if child and child.poll() is None:
            os.kill(child.pid, signal.SIGTERM)  # not wait(): the loop below is in it
        os._exit(0)
    signal.signal(signal.SIGTERM, stop)
    while True:
        child = subprocess.Popen(p["ProgramArguments"], env=p["EnvironmentVariables"], stdout=log, stderr=log, cwd="/", **who)
        child.wait(); time.sleep(0.5)
def bootstrap(domain, plist):
    label = plistlib.load(open(plist, "rb"))["Label"]
    f = file(domain + "/" + label)
    if f.exists() or (D / ("disabled+" + f.name)).exists(): sys.exit(5)
    s = subprocess.Popen([sys.executable, __file__, "_supervise", plist, domain.split("/")[1]], start_new_session=True,
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    f.write_text(str(s.pid))
cmd, a = sys.argv[1], sys.argv[2:]
if cmd == "_supervise": supervise(a[0], int(a[1]))
elif cmd == "bootstrap": bootstrap(a[0], a[1])
elif cmd == "bootout":
    if not file(a[0]).exists(): sys.exit(3)
    pid = int(file(a[0]).read_text()); os.kill(pid, signal.SIGTERM); file(a[0]).unlink()
elif cmd == "print": sys.exit(0 if a[0].count("/") == 1 or file(a[0]).exists() else 113)
elif cmd == "disable": (D / ("disabled+" + file(a[0]).name)).touch()
elif cmd == "enable": (D / ("disabled+" + file(a[0]).name)).unlink(missing_ok=True)
elif cmd == "asuser": os.execvp(a[1], a[1:])
elif cmd == "load": bootstrap("user/" + str(os.getuid()), a[0])
else: sys.exit("fake launchctl: " + cmd)
'''
SUDO = '''#!/bin/sh
[ "$1" = -v ] && exit 0
[ "$1" = -u ] && shift 2
exec "$@"
'''
WHISPER = '''#!%(python)s
import sys
from pathlib import Path
audio, out = Path(sys.argv[1]), Path(sys.argv[sys.argv.index("--output_dir") + 1])
(out / (audio.stem + ".txt")).write_text("%(text)s " + audio.stem)
'''
# The other home stands in for a real account; as root the script would refuse.
RUNNER = '''
import os, pwd, runpy, sys
home, script = sys.argv[1:3]
real = pwd.getpwuid(os.getuid())
pwd.getpwnam = lambda name: pwd.struct_passwd((name, "x", real.pw_uid, real.pw_gid, "", home, "/bin/sh"))
os.geteuid = lambda: 1000
sys.argv = [script, "sheldon"]
runpy.run_path(script, run_name="__main__")
'''


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def script(path, text):
    path.write_text(text)
    path.chmod(0o755)


def tree(path):
    return {str(f.relative_to(path)): hashlib.sha256(f.read_bytes()).hexdigest()
            for f in sorted(path.rglob("*")) if f.is_file() and "Logs" not in f.parts}


def same_files(now, before):
    assert now == before, "changed: " + ", ".join(k for k in now.keys() | before.keys() if now.get(k) != before.get(k))


class Mac:
    def __init__(self, td):
        self.td = Path(td).resolve()
        self.old, self.new = self.td / "Users/sheldon", self.td / "Users/ycs"
        self.bin = self.td / "bin"
        for d in (self.old, self.new, self.bin):
            d.mkdir(parents=True)
        fill = {"python": sys.executable, "state": str(self.td / "launchd"), "text": SECRET_TEXT}
        script(self.bin / "launchctl", LAUNCHCTL % fill)
        script(self.bin / "sudo", SUDO)
        script(self.bin / "whisper", WHISPER % fill)
        script(self.bin / "ffmpeg", "#!/bin/sh\n")
        self.port = free_port()
        self.src = self.source("good")
        self.env = {**os.environ, "HOME": str(self.new), "PATH": f"{self.bin}:{os.environ['PATH']}"}
        self.make_old()

    def source(self, name):
        src = self.td / name
        shutil.copytree(ROOT, src, ignore=shutil.ignore_patterns("tests", "__pycache__"))
        t = src / "com.cgotchi.dictaphone-worker.plist.template"
        t.write_text(t.read_text().replace("/opt/homebrew/bin", str(self.bin)).replace(
            "<string>15</string>", "<string>1</string>"))
        return src

    def make_old(self):
        cfg_dir = self.old / ".config/dictaphone"
        notes, digest = self.old / "SheldonExchange/notes", self.old / "SheldonExchange/notes-digest"
        for d in (cfg_dir, notes / "2027-01-01", digest, self.old / "Library/LaunchAgents",
                  self.old / "Library/Logs", self.old / ".cache/whisper", self.old / "dictaphone-receiver"):
            d.mkdir(parents=True)
        # Like the one on the Mac: made by hand, without 127.0.0.1.
        subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
                        "-nodes", "-days", "30", "-subj", "/CN=mini.local", "-addext",
                        "subjectAltName=DNS:mini.local,IP:192.0.2.1", "-keyout", cfg_dir / "key.pem",
                        "-out", cfg_dir / "cert.pem"], check=True, capture_output=True)
        (cfg_dir / "config.json").write_text(json.dumps({
            "token": TOKEN, "dir": str(notes), "digest_dir": str(digest), "outbox": str(digest / "outbox.jsonl"),
            "host": "0.0.0.0", "port": self.port, "max_bytes": 4096,
            "tls_cert": str(cfg_dir / "cert.pem"), "tls_key": str(cfg_dir / "key.pem")}))
        ledger, outbox, day = {}, [], ["# Dictaphone notes 2027-01-01\n"]
        for n in ("done-1", "done-2", "done-3"):
            ledger[n] = {"id": n, "note_id": n, "sha256": hashlib.sha256(n.encode()).hexdigest(), "state": "done",
                         "day": "2027-01-01", "transcript": f"{SECRET_TEXT} {n}"}
            outbox.append(json.dumps({"note_id": n, "transcript": f"{SECRET_TEXT} {n}",
                                      "digest_file": str(digest / "2027-01-01.md")}) + "\n")
            day.append(f"\n## {n}\n<!-- note:{n} -->\n\n{SECRET_TEXT} {n}\n")
        # Cut off while the old worker was transcribing it, and one not begun.
        for n, extra in (("busy-4", {"state": "processing", "claimed_at_epoch": time.time()}),
                         ("new-5", {"state": "received"})):
            (notes / "2027-01-01" / f"{n}.opus").write_bytes(n.encode())
            ledger[n] = {"id": n, "note_id": n, "sha256": hashlib.sha256(n.encode()).hexdigest(),
                         "day": "2027-01-01", **extra}
        (notes / "ledger.json").write_text(json.dumps(ledger))
        (digest / "outbox.jsonl").write_text("".join(outbox))
        (digest / "2027-01-01.md").write_text("".join(day))
        (self.old / ".cache/whisper/turbo.pt").write_bytes(b"model")
        for f in ("receiver.py", "transcribe_digest.py", "note_ledger.py"):
            shutil.copy(ROOT / f, self.old / "dictaphone-receiver" / f)
            (self.old / "dictaphone-receiver" / f).chmod(0o700)
        for name in ("receiver", "worker"):
            t = (self.src / f"com.cgotchi.dictaphone-{name}.plist.template").read_text()
            if name == "worker":  # can't transcribe, so the two notes stay waiting
                t = t.replace(str(self.bin), "/nowhere")
            (self.old / f"Library/LaunchAgents/com.sheldon.dictaphone-{name}.plist").write_text(
                t.replace("com.cgotchi", "com.sheldon").replace("__HOME__", str(self.old)))

    def launchctl(self, *a):
        return subprocess.run([self.bin / "launchctl", *a], capture_output=True).returncode

    def start_old(self):
        for name in ("receiver", "worker"):
            assert self.launchctl("bootstrap", f"user/{os.getuid()}",
                                  str(self.old / f"Library/LaunchAgents/com.sheldon.dictaphone-{name}.plist")) == 0
        # Its first pass rewrites the ledger; the tests compare the files from then on.
        log = self.td / f"launchd/com.sheldon.dictaphone-worker-{os.getuid()}.log"
        self.wait(lambda: self.health() and len(self.pids(self.old)) == 2 and "PENDING" in log.read_text())

    def close(self):
        for f in (self.td / "launchd").glob("*+*"):
            if not f.name.startswith("disabled"):
                try:
                    os.kill(int(f.read_text()), signal.SIGTERM)
                except ProcessLookupError:
                    pass
        time.sleep(0.5)

    def wait(self, condition, seconds=30):
        end = time.time() + seconds
        while not condition():
            assert time.time() < end, "timed out"
            time.sleep(0.2)

    def request(self, path, body=None, headers=None):
        ctx = ssl.create_default_context(cafile=str(self.old / ".config/dictaphone/cert.pem"))
        ctx.check_hostname = False
        r = urllib.request.Request(f"https://127.0.0.1:{self.port}{path}", data=body, headers=headers or {})
        try:
            with urllib.request.urlopen(r, timeout=5, context=ctx) as resp:
                return resp.status
        except urllib.error.HTTPError as e:
            return e.code

    def health(self):
        try:
            return self.request("/health") == 200
        except OSError:
            return False

    def post(self, note_id, body):
        return self.request("/notes", body, {"Authorization": f"Bearer {TOKEN}", "X-Note-Id": note_id})

    def pids(self, home):
        r = subprocess.run(["pgrep", "-f", f"{home}/dictaphone-receiver/"], capture_output=True, text=True)
        return r.stdout.split()

    def command(self, src):
        return [sys.executable, "-c", RUNNER, str(self.old), str(src / "move_from_account.py")]

    def move(self, src=None):
        r = subprocess.run(self.command(src or self.src), env=self.env, capture_output=True, text=True, timeout=200)
        out = r.stdout + r.stderr
        assert TOKEN not in out and SECRET_TEXT not in out and "PRIVATE KEY" not in out, out
        return r.returncode, out

    def start_then_kill(self, sig):
        """Cut a move off after the old copy has stopped, while the new one is being installed."""
        slow = self.source(f"slow-{sig}")
        (slow / "install.sh").write_text(f"touch {self.td}/installing; sleep 60\n")
        p = subprocess.Popen(self.command(slow), env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, start_new_session=True)
        self.wait((self.td / "installing").exists)
        assert not self.pids(self.old)
        if sig == signal.SIGKILL:
            os.killpg(p.pid, sig)
        else:
            os.kill(p.pid, sig)
        out = p.communicate(timeout=100)[0]
        (self.td / "installing").unlink()
        return p.returncode, out

    def modes(self):
        return {stat.S_IMODE((self.old / "dictaphone-receiver" / f).stat().st_mode)
                for f in ("receiver.py", "transcribe_digest.py")}

    def check_moved(self, old_before):
        notes = self.new / "CGotchiNotes"
        assert not self.pids(self.old) and self.modes() == {0}
        assert len(self.pids(self.new)) == 2 and self.health()
        cfg = json.loads((self.new / ".config/dictaphone/config.json").read_text())
        assert cfg["token"] == TOKEN and cfg["port"] == self.port and cfg["max_bytes"] == 4096, cfg
        assert str(self.old) not in json.dumps(cfg), cfg
        for f in ("cert.pem", "key.pem"):
            assert (self.new / ".config/dictaphone" / f).read_bytes() == \
                (self.old / ".config/dictaphone" / f).read_bytes()
        for f in ("config.json", "key.pem"):
            assert stat.S_IMODE((self.new / ".config/dictaphone" / f).stat().st_mode) == 0o600
        assert (self.new / ".cache/whisper/turbo.pt").read_bytes() == b"model"
        ids = ["busy-4", "done-1", "done-2", "done-3", "new-5"]
        outbox = notes / "outbox.jsonl"
        self.wait(lambda: len(outbox.read_text().splitlines()) >= 5)
        time.sleep(1.5)  # a second pass must add nothing
        records = [json.loads(line) for line in outbox.read_text().splitlines()]
        assert sorted(r["note_id"] for r in records) == ids, records
        assert {r["digest_file"] for r in records} == {str(notes / "2027-01-01.md")}, records
        day = (notes / "2027-01-01.md").read_text()
        assert all(day.count(f"<!-- note:{i} -->") == 1 for i in ids), day
        assert not list(notes.rglob("*.opus"))
        assert self.post("done-1", b"done-1") == 200 and self.post("busy-4", b"busy-4") == 200  # sent again
        assert self.post("done-1", b"other") == 409
        same_files(tree(self.old), old_before)


@contextmanager
def mac(running=True):
    with tempfile.TemporaryDirectory() as td:
        m = Mac(td)
        try:
            if running:
                m.start_old()
            yield m
        finally:
            m.close()


def test_move_and_again():
    with mac() as m:
        before = tree(m.old)
        code, out = m.move()
        assert code == 0 and "DONE" in out, out
        m.check_moved(before)
        assert m.post("fresh-6", b"fresh-6") == 201
        pids = m.pids(m.new)
        code, out = m.move()
        assert code == 0 and "Already moved" in out and "DONE" in out, out
        assert m.pids(m.new) == pids
        m.wait(lambda: "fresh-6" in (m.new / "CGotchiNotes/outbox.jsonl").read_text())
    print("move, then a second run PASS")


def test_old_copy_was_down():
    with mac(running=False) as m:
        before = tree(m.old)
        code, out = m.move()
        assert code == 0, out
        m.check_moved(before)
    print("move with the old copy down PASS")


def check_back(m, before, out):
    assert "NOT MOVED" in out and "running again" in out, out
    assert len(m.pids(m.old)) == 2 and m.health() and m.modes() == {0o700}
    assert not m.pids(m.new) and not list(m.new.glob("CGotchiNotes*"))
    assert not list((m.new / "Library/LaunchAgents").glob("*"))
    assert not list((m.new / ".config/dictaphone").iterdir()), "token and key must not stay behind"
    same_files(tree(m.old), before)


def test_failed_health_check():
    with mac() as m:
        before = tree(m.old)
        bad = m.source("bad")
        text = (bad / "receiver.py").read_text()
        # Starts, so it isn't caught as a crash, but never answers.
        (bad / "receiver.py").write_text(text.replace('if self.path == "/health":', 'if self.path == "/never":'))
        code, out = m.move(bad)
        assert code == 1 and "health check FAILED" in out, out
        check_back(m, before, out)
        crash = m.source("crash")
        (crash / "transcribe_digest.py").write_text("raise SystemExit(1)\n")
        code, out = m.move(crash)
        assert code == 1 and "worker is not running" in out, out
        check_back(m, before, out)
        code, out = m.move()
        assert code == 0, out
        m.check_moved(before)
    print("failed health check, old copy back, then a good run PASS")


def test_cut_off():
    with mac() as m:
        before = tree(m.old)
        code, out = m.start_then_kill(signal.SIGTERM)  # like closing Terminal
        assert code == 1 and "interrupted" in out, out
        check_back(m, before, out)
        m.start_then_kill(signal.SIGKILL)  # like a power cut: nobody can tidy up
        assert not m.pids(m.old) and not m.pids(m.new)
        code, out = m.move()
        assert code == 0, out
        m.check_moved(before)
    print("cut-off move PASS")


def test_refusals():
    with mac() as m:
        before = tree(m.old)
        mine = m.new / "CGotchiNotes/mine.txt"
        mine.parent.mkdir()
        mine.write_text("mine")
        code, out = m.move()
        assert code == 1 and "already has" in out, out
        assert mine.read_text() == "mine"
        mine.unlink()
        (m.bin / "whisper").unlink()
        code, out = m.move()
        assert code == 1 and "whisper" in out, out
        assert len(m.pids(m.old)) == 2 and m.health() and tree(m.old) == before
    print("refusals leave everything alone PASS")


if __name__ == "__main__":
    # Names on the command line run just those; they can run side by side.
    tests = [n for n in list(globals()) if n.startswith("test_")]
    for name in sys.argv[1:] or tests:
        globals()[name]()
    print("ALL MOVE TESTS PASS")
