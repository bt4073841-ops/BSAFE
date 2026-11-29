#!/usr/bin/env python3
"""Smoke test: escrow argv builder, file size gate, and redaction."""
import importlib.util
import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("bsafe_recovery_server", ROOT / "server.py")
server = importlib.util.module_from_spec(spec)
assert spec.loader is not None
spec.loader.exec_module(server)

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


def expect_raises(callable_fn, msg_substr, note):
    try:
        callable_fn()
        errors.append(f"{note}: expected error containing {msg_substr!r}")
    except ValueError as e:
        if msg_substr.lower() not in str(e).lower():
            errors.append(f"{note}: got {e!r}, want substring {msg_substr!r}")


good_escrow_abs = None
short_escrow_abs = None
old_cwd = os.getcwd()

try:
    tdir = Path(__file__).resolve().parent
    os.chdir(str(tdir))
    with tempfile.NamedTemporaryFile(dir=str(tdir), delete=False, suffix=".bsescrow") as f:
        f.write(b"\x00" * server._BSFRKE1_V1_ESCROW_FILE_BYTES)
        good_escrow_abs = f.name
    with tempfile.NamedTemporaryFile(dir=str(tdir), delete=False, suffix=".bsescrow") as f:
        f.write(b"\x00" * (server._BSFRKE1_V1_ESCROW_FILE_BYTES - 1))
        short_escrow_abs = f.name

    # Basename only so resolve_user_host_path never rewrites a Windows "C:\..." temp path to /Users/...
    good_escrow = os.path.basename(good_escrow_abs)
    short_escrow = os.path.basename(short_escrow_abs)

    expect_raises(
        lambda: server._validate_escrow_file_path(short_escrow, label="recovery_escrow"),
        "124",
        "short escrow file",
    )

    av = server._crypto_unlock_argv(
        {"recovery_escrow": good_escrow, "recovery_password": "hunter22!!", "password": "x"}
    )
    check("--recovery-escrow" in av, "missing --recovery-escrow")
    check(good_escrow_abs in av, "missing escrow path in argv")
    check("--recovery-password" in av, "missing --recovery-password")
    check("--password" in av, "missing --password")
    check(av.index("--recovery-escrow") < av.index("--password"), "escrow should precede password in argv")

    av2 = server.redact_argv_for_ui(av)
    check(av2.count("[redacted]") == 2, f"expected 2 redacted secrets, got {av2}")

    expect_raises(
        lambda: server._crypto_unlock_argv({"recovery_password": "x"}),
        "recovery_escrow",
        "recovery_password without escrow",
    )
    expect_raises(
        lambda: server._crypto_unlock_argv({"escrow_binding_repo_path": r"e:\foo"}),
        "recovery_escrow",
        "binding without escrow",
    )
finally:
    try:
        os.chdir(old_cwd)
    except OSError:
        pass
    for p in (good_escrow_abs, short_escrow_abs):
        if p:
            try:
                os.unlink(p)
            except OSError:
                pass

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
