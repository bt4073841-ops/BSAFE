#!/usr/bin/env python3
"""Smoke test: iwctl colour/control codes do not leak into SSIDs."""
from pathlib import Path
import importlib.util
import sys

ROOT = Path(__file__).resolve().parents[1]
SERVER = ROOT / "server.py"

spec = importlib.util.spec_from_file_location("bsafe_recovery_web_server", SERVER)
if spec is None or spec.loader is None:
    raise SystemExit("could not load server.py")
server = importlib.util.module_from_spec(spec)
spec.loader.exec_module(server)

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check(server._clean_iwctl_text("\x1b[0m BT") == "BT", "ANSI reset was not stripped")
check(server._clean_iwctl_text("[][0m BT") == "BT", "rendered ANSI artifact was not stripped")

text_networks = """
                               Available networks
    Network name                    Security            Signal
  \x1b[0m BT                         psk                 ****
"""
parsed_text = server._wifi_networks_from_text(text_networks)
check(parsed_text and parsed_text[0]["ssid"] == "BT", "text parser leaked ANSI into SSID")
check(parsed_text and parsed_text[0]["security"] == "psk", "text parser security parse failed")

parsed_json = server._wifi_networks_from_json({
    "networks": [
        {"name": "\x1b[0m BT", "type": "\x1b[32mpsk\x1b[0m", "signal_strength": -45}
    ]
})
check(parsed_json and parsed_json[0]["ssid"] == "BT", "json parser leaked ANSI into SSID")
check(parsed_json and parsed_json[0]["security"] == "psk", "json parser leaked ANSI into security")

source = SERVER.read_text(encoding="utf-8")
check("_iwd_code, iwd_line, _ = run_system_argv" in source, "iwd systemctl result unpacking regressed")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
