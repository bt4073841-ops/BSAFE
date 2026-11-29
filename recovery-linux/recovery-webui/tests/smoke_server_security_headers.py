#!/usr/bin/env python3
"""Smoke test: recovery web server sends core hardening headers."""
from pathlib import Path
import sys

server_py = (Path(__file__).resolve().parents[1] / "server.py").read_text(encoding="utf-8")
errors: list[str] = []


def must_contain(haystack: str, needle: str, label: str) -> None:
    if needle not in haystack:
        errors.append(f"missing in {label}: {needle!r}")


must_contain(server_py, "def _send_common_security_headers", "server.py")
must_contain(server_py, "\"Referrer-Policy\", \"no-referrer\"", "server.py")
must_contain(server_py, "\"X-Frame-Options\", \"DENY\"", "server.py")
must_contain(server_py, "\"Cross-Origin-Resource-Policy\", \"same-origin\"", "server.py")
must_contain(server_py, "\"Content-Security-Policy\"", "server.py")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
