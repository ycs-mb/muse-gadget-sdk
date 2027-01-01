#!/usr/bin/env python3
"""Move the CGotchi note receiver from another account on this Mac to this one.

    /usr/bin/python3 move_from_account.py sheldon

Run it in Terminal, in the account that should have the notes, without sudo: it
asks for the Mac password itself, because it has to read the other account.

It stops the other account's receiver and worker, copies the config, token,
certificate, notes, ledger, transcripts and outbox, and runs install.sh here.
The port, token and certificate stay the same, so the Gotchi needs no new setup.
If the new receiver doesn't answer, the old one is started again. Nothing in the
other account is moved or deleted: its two scripts are only made unreadable, so
that neither launchd nor a watchdog can start them. Running this again is safe.
"""
import json, os, plistlib, pwd, shutil, signal, socket, subprocess, sys, time
from pathlib import Path

SRC = Path(__file__).resolve().parent
HOME = Path.home()
CFG_DIR = HOME / ".config/dictaphone"
CONFIG = CFG_DIR / "config.json"
STATE = CFG_DIR / "move.json"
TRANSCRIPTS = HOME / "CGotchiNotes"
NOTES = TRANSCRIPTS / "incoming"
OLD_LABELS = ("com.sheldon.dictaphone-worker", "com.sheldon.dictaphone-receiver")
SIGNALS = (signal.SIGINT, signal.SIGHUP, signal.SIGTERM)
NEW_LABELS = ("com.cgotchi.dictaphone-worker", "com.cgotchi.dictaphone-receiver")
SCRIPTS = ("receiver.py", "transcribe_digest.py")


class MoveError(Exception):
    pass


def run(*cmd, check=True):
    r = subprocess.run([str(c) for c in cmd], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if check and r.returncode:
        raise MoveError(f"{' '.join(str(c) for c in cmd[:4])}: {r.stderr.decode(errors='replace').strip()}")
    return r


def sudo(*cmd, check=True):
    return run("sudo", *cmd, check=check)


def wait_for(condition, seconds=30):
    deadline = time.time() + seconds
    while not condition():
        if time.time() > deadline:
            return False
        time.sleep(0.5)
    return True


def program(home, script):
    """pgrep/pkill pattern for one of our scripts in an account's home."""
    return f"{home}/dictaphone-receiver/{script}".replace(".", r"\.")


def write_private(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)  # umask 077
    os.replace(tmp, path)


def write_json(path, obj):
    write_private(path, (json.dumps(obj, indent=2) + "\n").encode())


def healthy():
    return run("bash", SRC / "health.sh", CONFIG, check=False).returncode == 0


def new_running():
    return [s for s in SCRIPTS if run("pgrep", "-U", os.getuid(), "-f", program(HOME, s), check=False).returncode == 0]


def port_open(port):
    with socket.socket() as s:
        s.settimeout(2)
        return s.connect_ex(("127.0.0.1", port)) == 0


class Old:
    """The other account's receiver and worker."""

    def __init__(self, account):
        self.account = pwd.getpwnam(account)
        self.home = Path(self.account.pw_dir)
        self.code = self.home / "dictaphone-receiver"
        self.domains = {}  # label -> launchd domain it was loaded in

    def running(self):
        return [s for s in SCRIPTS if sudo("pgrep", "-U", self.account.pw_uid, "-f", program(self.home, s),
                                           check=False).returncode == 0]

    def find_domains(self):
        for label in OLD_LABELS:
            for domain in (f"user/{self.account.pw_uid}", f"gui/{self.account.pw_uid}"):
                if sudo("launchctl", "print", f"{domain}/{label}", check=False).returncode == 0:
                    self.domains[label] = domain

    def config(self):
        r = sudo("cat", self.home / ".config/dictaphone/config.json", check=False)
        if r.returncode:
            raise MoveError(f"found no receiver config in the {self.account.pw_name} account")
        cfg = json.loads(r.stdout)

        def path(key, default):
            value = str(cfg.get(key) or default)
            return self.home / value[2:] if value.startswith("~/") else Path(value)
        digest = path("digest_dir", "~/SheldonExchange/notes-digest")
        return cfg, {"notes": path("dir", "~/SheldonExchange/notes"), "digest": digest,
                     "outbox": path("outbox", digest / "outbox.jsonl"),
                     "cert": path("tls_cert", "~/.config/dictaphone/cert.pem"),
                     "key": path("tls_key", "~/.config/dictaphone/key.pem")}

    def stop(self):
        sudo("chmod", "000", *[self.code / s for s in SCRIPTS])
        for label, domain in self.domains.items():
            sudo("launchctl", "disable", f"{domain}/{label}", check=False)
            sudo("launchctl", "bootout", f"{domain}/{label}", check=False)
        for script in SCRIPTS:  # any started without launchd
            sudo("pkill", "-U", self.account.pw_uid, "-f", program(self.home, script), check=False)
        if not wait_for(lambda: not self.running()):
            raise MoveError("the old receiver didn't stop")

    def start(self):
        """Undo stop(). True when both are running again."""
        def both():
            return len(self.running()) == len(SCRIPTS)
        sudo("chmod", "700", *[self.code / s for s in SCRIPTS], check=False)
        agents = self.home / "Library/LaunchAgents"
        for label, domain in self.domains.items():
            sudo("launchctl", "enable", f"{domain}/{label}", check=False)
            sudo("launchctl", "bootstrap", domain, agents / f"{label}.plist", check=False)
        if wait_for(both, 15):
            return True
        for label in OLD_LABELS:  # as done over SSH, for an account nobody is signed in to
            sudo("launchctl", "asuser", self.account.pw_uid, "sudo", "-u", self.account.pw_name,
                 "launchctl", "load", agents / f"{label}.plist", check=False)
        return wait_for(both)


def copy_dir(source, dest):
    """Copy as root, write as this account: everything ends up owned by it."""
    dest.mkdir(parents=True, exist_ok=True)
    reader = subprocess.Popen(["sudo", "env", "COPYFILE_DISABLE=1", "tar", "-C", str(source), "-cf", "-", "."],
                              stdout=subprocess.PIPE)
    writer = subprocess.run(["tar", "-C", str(dest), "-xf", "-"], stdin=reader.stdout)
    reader.stdout.close()
    if reader.wait() or writer.returncode:
        raise MoveError(f"couldn't copy {source}")
    if any(p.is_symlink() for p in dest.rglob("*")):
        raise MoveError(f"unexpected link in {source}")


def copy_notes(paths):
    copy_dir(paths["digest"], TRANSCRIPTS)
    copy_dir(paths["notes"], NOTES)
    ledger = NOTES / "ledger.json"
    if ledger.exists():
        entries = json.loads(ledger.read_text())
        for entry in entries.values():
            if entry.get("state") == "processing":  # its worker is stopped
                entry["state"] = "received"
        write_json(ledger, entries)
    if sudo("test", "-f", paths["outbox"], check=False).returncode == 0:
        lines = sudo("cat", paths["outbox"]).stdout.decode().replace(
            json.dumps(str(paths["digest"]))[:-1] + "/", json.dumps(str(TRANSCRIPTS))[:-1] + "/")
        write_private(TRANSCRIPTS / "outbox.jsonl", lines.encode())


def copy_settings(cfg, paths):
    cert, key = CFG_DIR / "cert.pem", CFG_DIR / "key.pem"
    write_private(cert, sudo("cat", paths["cert"]).stdout)
    write_private(key, sudo("cat", paths["key"]).stdout)
    write_json(CONFIG, {**cfg, "dir": str(NOTES), "digest_dir": str(TRANSCRIPTS),
                        "outbox": str(TRANSCRIPTS / "outbox.jsonl"),
                        "tls_cert": str(cert), "tls_key": str(key)})


def copy_whisper_models(old):
    """Saves downloading them again. Whisper checks them, and fetches what is missing."""
    source, dest = old.home / ".cache/whisper", HOME / ".cache/whisper"
    for name in sudo("ls", source, check=False).stdout.decode().split():
        if not name.endswith(".pt") or (dest / name).exists():
            continue
        if shutil.disk_usage(HOME).free < 5 * 1024 ** 3:
            return
        dest.mkdir(parents=True, exist_ok=True)
        part = dest / (name + ".part")
        try:
            with open(part, "wb") as f:
                if subprocess.run(["sudo", "cat", str(source / name)], stdout=f).returncode == 0:
                    os.replace(part, dest / name)
        finally:
            if part.exists():
                part.unlink()


def ledger_ids(data):
    return set(json.loads(data or b"{}"))


def stop_new():
    for label in NEW_LABELS:
        run("launchctl", "bootout", f"gui/{os.getuid()}/{label}", check=False)
        plist = HOME / "Library/LaunchAgents" / f"{label}.plist"
        if plist.exists():
            plist.unlink()
    wait_for(lambda: not new_running())


def discard_copy(paths):
    """Take away what an unfinished move left here, after stop_new()."""
    if TRANSCRIPTS.exists():
        try:
            here = ledger_ids((NOTES / "ledger.json").read_bytes()) if (NOTES / "ledger.json").exists() else set()
            there = ledger_ids(sudo("cat", paths["notes"] / "ledger.json", check=False).stdout)
            only_copies = here <= there
        except ValueError:
            only_copies = False
        if only_copies:
            shutil.rmtree(TRANSCRIPTS)
        else:  # a note reached the new receiver: don't lose it
            kept = TRANSCRIPTS.with_name(time.strftime("CGotchiNotes-unfinished-%Y%m%d-%H%M%S"))
            TRANSCRIPTS.rename(kept)
            print(f"A note that came in during an unfinished move is in {kept}.", flush=True)
    for f in (CONFIG, CFG_DIR / "cert.pem", CFG_DIR / "key.pem"):
        if f.exists():
            f.unlink()


def check_here():
    """What can be checked before asking for a password."""
    if os.geteuid() == 0:
        raise MoveError("run this without sudo, in the account that should have the notes")
    if run("launchctl", "print", f"gui/{os.getuid()}", check=False).returncode:
        raise MoveError("sign in to this account on the Mac's screen first, so its services can run")
    template = plistlib.loads((SRC / "com.cgotchi.dictaphone-worker.plist.template").read_bytes())
    path = template["EnvironmentVariables"]["PATH"]
    for program in ("whisper", "ffmpeg"):
        if not shutil.which(program, path=path):
            raise MoveError(f"this account can't use {program}, which writes the transcripts")


def install():
    r = run("bash", SRC / "install.sh", check=False)
    if r.returncode:
        raise MoveError("the new receiver didn't start: " + r.stderr.decode(errors="replace").strip())


def finish(account):
    write_json(STATE, {"from": account, "state": "done"})
    days = len(list(TRANSCRIPTS.glob("????-??-??.md")))
    waiting = len(list(NOTES.glob("*/*.opus")))
    print(f"\nDONE. Gotchi notes now arrive in this account ({pwd.getpwuid(os.getuid()).pw_name}).\n"
          f"  Transcripts: {TRANSCRIPTS}  (one file per day, {days} so far)\n"
          f"  Notes still to transcribe: {waiting}\n"
          f"  The {account} copy is switched off. Its files are still there.\n")


def move(account):
    state = json.loads(STATE.read_text()) if STATE.exists() else {}
    if account == pwd.getpwuid(os.getuid()).pw_name:
        raise MoveError(f"this is the {account} account; run it in the one that should have the notes")
    check_here()
    if state.get("state") == "done":
        print("Already moved. Checking that it runs...")
        if len(new_running()) < len(SCRIPTS) or not healthy():
            install()
        return finish(account)
    if not state and (CONFIG.exists() or (TRANSCRIPTS.exists() and any(TRANSCRIPTS.iterdir()))):
        raise MoveError(f"this account already has a receiver config or files in {TRANSCRIPTS}")

    print("Type your Mac password if asked. It doesn't show while you type.", flush=True)
    if subprocess.run(["sudo", "-v"]).returncode:
        raise MoveError("couldn't get permission to read the other account")
    old = Old(account)
    cfg, paths = old.config()
    port = int(cfg.get("port", 8443))

    if state:  # an earlier run was cut off
        old.domains = state["domains"]
        was_running = state["was_running"]
        if not old.running() and CONFIG.exists() and healthy():
            install()
            return finish(account)
        stop_new()
        discard_copy(paths)
    else:
        old.find_domains()
        was_running = bool(old.running())
    write_json(STATE, {"from": account, "state": "moving", "domains": old.domains, "was_running": was_running})
    stopped = bool(state)  # an earlier run may have left the old copy off
    try:
        copy_settings(cfg, paths)
        if old.running() and not healthy():
            raise MoveError("the health check doesn't work with the receiver that runs now")
        print("Copying the speech model, if it isn't here yet...", flush=True)
        copy_whisper_models(old)
        print(f"Stopping the {account} copy and moving the notes...", flush=True)
        stopped = True
        old.stop()
        if not wait_for(lambda: not port_open(port)):
            raise MoveError(f"something else is using port {port}")
        copy_notes(paths)
        print("Starting the receiver here...", flush=True)
        install()
    except BaseException as e:
        for s in SIGNALS:
            signal.signal(s, signal.SIG_IGN)
        stop_new()
        restored = True
        if not stopped:
            result = f"Nothing was changed in the {account} account."
        elif not was_running:
            sudo("chmod", "700", *[old.code / s for s in SCRIPTS], check=False)
            result = f"The {account} copy wasn't running before, and isn't now."
        elif old.start() and wait_for(healthy):
            result = f"The {account} copy is running again, as before."
        else:
            restored = False
            result = (f"The {account} copy did NOT start again. The Gotchi keeps new notes until a receiver "
                      "answers, so none are lost. Run the same command again.")
        discard_copy(paths)
        if restored:  # otherwise the next run needs to know how the old copy ran
            STATE.unlink()
        raise MoveError(f"{e or type(e).__name__}\n{result}")
    finish(account)


def main():
    os.umask(0o077)
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    def cut_off(signum, frame):
        raise MoveError("the move was interrupted")
    for s in SIGNALS:
        signal.signal(s, cut_off)
    try:
        move(sys.argv[1])
    except MoveError as e:
        sys.exit(f"\nNOT MOVED: {e}")


if __name__ == "__main__":
    main()
