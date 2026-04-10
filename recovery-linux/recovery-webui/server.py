#!/usr/bin/env python3
"""
Localhost-only API and static files for BSAFE Linux recovery.
Spawns /usr/bin/bsafe-recovery (never a shell). One recovery job at a time.
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote, urlparse

def redact_argv_for_ui(av: list[str]) -> list[str]:
    out: list[str] = []
    i = 0
    while i < len(av):
        if av[i] == "--password" and i + 1 < len(av):
            out.extend(["--password", "[redacted]"])
            i += 2
        else:
            out.append(av[i])
            i += 1
    return out


LISTEN = os.environ.get("BSAFE_RECOVERY_WEB_BIND", "127.0.0.1")
PORT = int(os.environ.get("BSAFE_RECOVERY_WEB_PORT", "8765"))
BSAFE_BIN = os.environ.get("BSAFE_RECOVERY_BIN", "/usr/bin/bsafe-recovery")
STATIC_DIR = Path(__file__).resolve().parent / "static"

# Writable output roots (realpath must start with one of these, or equal).
OUT_ROOTS = ("/tmp", "/home", "/mnt", "/media", "/var/tmp")

_recovery_lock = threading.Lock()
_manifest_re = re.compile(r"^[A-Za-z0-9._\-]+\.bsm$")
_at_re = re.compile(r"^[A-Za-z0-9._\-]+$")


def _real(p: str) -> str:
    try:
        return os.path.realpath(p)
    except OSError:
        return ""


def _validate_repo(repo: str) -> str:
    if not repo or not isinstance(repo, str):
        raise ValueError("repo is required")
    r = _real(os.path.abspath(repo.strip()))
    if not r or not os.path.isdir(r):
        raise ValueError("repository path must be an existing directory")
    return r


def _validate_manifest_name(name: str) -> str:
    if not name or not isinstance(name, str):
        raise ValueError("manifest name is required")
    base = os.path.basename(name.strip())
    if base != name.strip() or not _manifest_re.match(base):
        raise ValueError("invalid manifest file name")
    return base


def _validate_at(prefix: str) -> str:
    if not prefix or not isinstance(prefix, str):
        raise ValueError("at prefix is required")
    p = prefix.strip()
    if not _at_re.match(p):
        raise ValueError("invalid --at prefix")
    return p


def _validate_out(path: str, *, block_device: bool = False) -> str:
    if not path or not isinstance(path, str):
        raise ValueError("output path is required")
    raw = path.strip()
    if block_device:
        if ".." in raw or not raw.startswith("/dev/"):
            raise ValueError("invalid block device path")
        rp = _real(raw)
        if not rp.startswith("/dev/") or not os.path.exists(rp):
            raise ValueError("block device must exist under /dev")
        return rp
    ap = os.path.abspath(raw)
    rp = _real(ap)
    if not rp:
        raise ValueError("invalid output path")
    parent = rp if os.path.isdir(rp) else _real(os.path.dirname(rp))
    ok = False
    for root in OUT_ROOTS:
        rr = _real(root)
        if parent == rr or parent.startswith(rr + os.sep):
            ok = True
            break
    if not ok:
        raise ValueError("output must be under /tmp, /home, /mnt, /media, or /var/tmp")
    return ap


def _validate_browse_path(p: str | None) -> str | None:
    if p is None or p == "":
        return None
    if not isinstance(p, str):
        raise ValueError("invalid path")
    # Windows-style or POSIX inside snapshot; allow backslashes and common chars.
    if len(p) > 4096 or "\x00" in p:
        raise ValueError("path too long or invalid")
    return p


def _password_arg(src: str | None) -> list[str]:
    if not src:
        return []
    if not isinstance(src, str):
        raise ValueError("invalid password field")
    return ["--password", src]


def _pick_manifest_args(params: dict) -> list[str]:
    if params.get("use_latest"):
        return ["--latest"]
    if params.get("at_prefix"):
        return ["--at", _validate_at(str(params["at_prefix"]))]
    if params.get("manifest"):
        return ["--manifest", _validate_manifest_name(str(params["manifest"]))]
    raise ValueError("provide manifest, at_prefix, or use_latest")


def build_argv(op: str, params: dict) -> list[str]:
    cmd = [BSAFE_BIN]
    if op == "version":
        return cmd + ["version"]
    if op == "help":
        return cmd + ["help"]
    if op == "list":
        repo = _validate_repo(params["repo"])
        out = cmd + ["list", "--repo", repo]
        if params.get("volume"):
            v = str(params["volume"]).strip()
            if len(v) >= 2 and v[1] == ":":
                v = v[:2].upper()
            if len(v) != 2 or v[1] != ":" or not ("A" <= v[0] <= "Z"):
                raise ValueError("volume must be like C:")
            out += ["--volume", v]
        return out
    if op == "repo_preview":
        return cmd + ["repo-preview", "--repo", _validate_repo(params["repo"])]
    if op == "browse_list_dir":
        repo = _validate_repo(params["repo"])
        extra = _pick_manifest_args(params)
        argv = cmd + ["browse", "--repo", repo] + extra + ["--list-dir"]
        bp = _validate_browse_path(params.get("path"))
        if bp is not None:
            argv += ["--path", bp]
        return argv
    if op == "get":
        repo = _validate_repo(params["repo"])
        extra = _pick_manifest_args(params)
        path = params.get("path")
        if not path or not isinstance(path, str):
            raise ValueError("path is required for get")
        out = _validate_out(params["out"])
        argv = cmd + ["get", "--repo", repo] + extra + ["--path", path.strip(), "--out", out]
        argv += _password_arg(params.get("password"))
        if params.get("best_effort"):
            argv.append("--best-effort")
        return argv
    if op == "verify":
        repo = _validate_repo(params["repo"])
        extra = _pick_manifest_args(params)
        argv = cmd + ["verify", "--repo", repo] + extra
        if params.get("quick"):
            argv.append("--quick")
        if params.get("check_seal"):
            argv.append("--check-seal")
        argv += _password_arg(params.get("password"))
        return argv
    if op == "restore":
        repo = _validate_repo(params["repo"])
        extra = _pick_manifest_args(params)
        erase = bool(params.get("erase_disk")) and bool(params.get("confirm_erase"))
        out = _validate_out(params["out"], block_device=erase)
        argv = cmd + ["restore", "--repo", repo] + extra + ["--out", out]
        argv += _password_arg(params.get("password"))
        if params.get("best_effort"):
            argv.append("--best-effort")
        if params.get("out_size"):
            argv += ["--out-size", str(params["out_size"]).strip()]
        if params.get("extra_free"):
            argv += ["--extra-free", str(params["extra_free"]).strip()]
        rw = params.get("restore_workers")
        if rw is not None and rw != "":
            try:
                argv += ["--restore-workers", str(int(rw))]
            except (TypeError, ValueError) as e:
                raise ValueError("invalid restore_workers") from e
        if params.get("restore_pack_order"):
            argv.append("--restore-pack-order")
        if erase:
            argv.append("--i-know-this-will-erase-the-disk")
        return argv
    raise ValueError("unknown op")


def run_system_argv(argv: list[str], timeout: int = 120) -> tuple[int, str, str]:
    p = subprocess.run(
        argv,
        capture_output=True,
        text=True,
        timeout=timeout,
        env={**os.environ, "LC_ALL": "C.UTF-8"},
    )
    return p.returncode, p.stdout or "", p.stderr or ""


def run_recovery_argv(argv: list[str]) -> tuple[int, str, str]:
    # Restore / full verify can run for hours.
    p = subprocess.run(
        argv,
        capture_output=True,
        text=True,
        timeout=None,
        env={**os.environ, "LC_ALL": "C.UTF-8"},
    )
    return p.returncode, p.stdout or "", p.stderr or ""


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args) -> None:
        return

    def _send(self, code: int, body: bytes, ctype: str) -> None:
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _json(self, code: int, obj: dict) -> None:
        b = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self._send(code, b, "application/json; charset=utf-8")

    def do_GET(self) -> None:
        u = urlparse(self.path)
        path = unquote(u.path)

        if path == "/api/health":
            self._json(200, {"ok": True})
            return

        if path == "/api/v1/system/lsblk":
            code, out, err = run_system_argv(["lsblk", "-o", "NAME,SIZE,FSTYPE,MOUNTPOINTS,MODEL", "-J"], 60)
            self._json(200, {"ok": code == 0, "code": code, "stdout": out, "stderr": err})
            return

        if path == "/api/v1/system/ip":
            code, out, err = run_system_argv(["ip", "-br", "a"], 30)
            self._json(200, {"ok": code == 0, "code": code, "stdout": out, "stderr": err})
            return

        if path == "/api/v1/system/journal":
            code, out, err = run_system_argv(["journalctl", "-b", "-n", "200", "--no-pager"], 60)
            self._json(200, {"ok": code == 0, "code": code, "stdout": out or err, "stderr": err})
            return

        if path == "/api/v1/system/wifi":
            code, out, err = run_system_argv(["/bin/sh", "/usr/local/sbin/bsafe-wifi-status"], 45)
            self._json(
                200,
                {"ok": code == 0, "code": code, "stdout": out or err, "stderr": err},
            )
            return

        if path == "/" or path == "/index.html":
            index = STATIC_DIR / "index.html"
            if not index.is_file():
                self._send(500, b"missing static", "text/plain; charset=utf-8")
                return
            self._send(200, index.read_bytes(), "text/html; charset=utf-8")
            return

        if path.startswith("/static/"):
            rel = path[len("/static/") :].lstrip("/")
            if ".." in rel or rel.startswith("/"):
                self._send(400, b"bad path", "text/plain; charset=utf-8")
                return
            f = (STATIC_DIR / rel).resolve()
            try:
                f.relative_to(STATIC_DIR.resolve())
            except ValueError:
                self._send(403, b"forbidden", "text/plain; charset=utf-8")
                return
            if not f.is_file():
                self._send(404, b"not found", "text/plain; charset=utf-8")
                return
            ctype = "text/css" if f.suffix == ".css" else "application/javascript" if f.suffix == ".js" else "application/octet-stream"
            self._send(200, f.read_bytes(), ctype)
            return

        self._send(404, b"not found", "text/plain; charset=utf-8")

    def do_POST(self) -> None:
        u = urlparse(self.path)
        if u.path != "/api/v1/run":
            self._send(404, b"not found", "text/plain; charset=utf-8")
            return
        try:
            ln = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            ln = 0
        if ln < 0:
            ln = 0
        if ln > 2_000_000:
            self._json(413, {"ok": False, "error": "body too large"})
            return
        raw = self.rfile.read(ln)
        try:
            body = json.loads(raw.decode("utf-8"))
        except json.JSONDecodeError:
            self._json(400, {"ok": False, "error": "invalid JSON"})
            return

        op = body.get("op")
        if not op:
            self._json(400, {"ok": False, "error": "missing op"})
            return
        if op == "poweroff":
            # logind + polkit (see /etc/polkit-1/rules.d/99-bsafe-recovery.rules); avoids sudo/sudoers in the image.
            subprocess.Popen(
                [
                    "busctl",
                    "--system",
                    "call",
                    "org.freedesktop.login1",
                    "/org/freedesktop/login1",
                    "org.freedesktop.login1.Manager",
                    "PowerOff",
                    "b",
                    "false",
                ]
            )
            self._json(200, {"ok": True, "stdout": "poweroff requested", "stderr": "", "code": 0})
            return
        if op == "reboot":
            subprocess.Popen(
                [
                    "busctl",
                    "--system",
                    "call",
                    "org.freedesktop.login1",
                    "/org/freedesktop/login1",
                    "org.freedesktop.login1.Manager",
                    "Reboot",
                    "b",
                    "false",
                ]
            )
            self._json(200, {"ok": True, "stdout": "reboot requested", "stderr": "", "code": 0})
            return

        try:
            argv = build_argv(str(op), body.get("params") or {})
        except ValueError as e:
            self._json(400, {"ok": False, "error": str(e)})
            return

        if not os.path.isfile(BSAFE_BIN) or not os.access(BSAFE_BIN, os.X_OK):
            self._json(500, {"ok": False, "error": f"missing executable: {BSAFE_BIN}"})
            return

        with _recovery_lock:
            code, out, err = run_recovery_argv(argv)

        self._json(
            200,
            {
                "ok": code == 0,
                "code": code,
                "stdout": out,
                "stderr": err,
                "argv": redact_argv_for_ui(argv),
            },
        )


def main() -> None:
    if not STATIC_DIR.is_dir():
        raise SystemExit(f"missing static dir: {STATIC_DIR}")
    httpd = ThreadingHTTPServer((LISTEN, PORT), Handler)
    httpd.daemon_threads = True
    print(f"bsafe-recovery-web listening on http://{LISTEN}:{PORT}/", flush=True)
    httpd.serve_forever()


if __name__ == "__main__":
    main()
