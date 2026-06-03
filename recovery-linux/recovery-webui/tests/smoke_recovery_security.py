#!/usr/bin/env python3
"""Smoke test: recovery live inbound firewall and localhost-only web UI."""
from pathlib import Path
import importlib.util
import sys

ROOT = Path(__file__).resolve().parents[1]
SERVER = ROOT / "server.py"
LIVE = ROOT.parent

spec = importlib.util.spec_from_file_location("bsafe_recovery_web_server", SERVER)
if spec is None or spec.loader is None:
    raise SystemExit("could not load server.py")
server = importlib.util.module_from_spec(spec)
spec.loader.exec_module(server)

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


unit = (LIVE / "build/includes/etc/systemd/system/bsafe-recovery-web.service").read_text(encoding="utf-8")
check("BSAFE_RECOVERY_WEB_BIND=127.0.0.1" in unit, "web service must pin localhost bind")

fw = LIVE / "build/includes/usr/local/sbin/bsafe-recovery-firewall"
check(fw.is_file(), "bsafe-recovery-firewall script missing")
check("policy drop" in fw.read_text(encoding="utf-8"), "firewall must drop inbound by default")

source = SERVER.read_text(encoding="utf-8")
check("_recovery_listen_host" in source, "server must force localhost on recovery live")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
