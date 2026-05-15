#!/usr/bin/env python3
"""Smoke test: SMB connect accepts Windows-style paths and usernames."""
import importlib.util
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("bsafe_recovery_server", ROOT / "server.py")
server = importlib.util.module_from_spec(spec)
assert spec.loader is not None
spec.loader.exec_module(server)

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check(server._smb_split_share(r"\\172.16.14.160\Backup") == ("172.16.14.160", "Backup"),
      "backslash UNC path was not normalized")
check(server._smb_split_share("//172.16.14.160/Backup") == ("172.16.14.160", "Backup"),
      "forward-slash UNC path was not accepted")
check(server._smb_split_share("smb://172.16.14.160/Backup") == ("172.16.14.160", "Backup"),
      "smb:// path was not accepted")

check(server._smb_normalize_user("172.16.14.160", r".\Adminm") == ("Adminm", "172.16.14.160"),
      r".\user should become a server-local account")
check(server._smb_normalize_user("nas01", "WORKGROUP/Adminm") == ("Adminm", "WORKGROUP"),
      "DOMAIN/user should be normalized like DOMAIN\\user")
check(server._smb_normalize_user("nas01", "Adminm") == ("Adminm", None),
      "plain username should stay plain")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
