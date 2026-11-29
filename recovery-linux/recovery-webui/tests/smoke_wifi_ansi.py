#!/usr/bin/env python3
"""Smoke test: colour/control codes do not leak into SSIDs; NM Wi-Fi helpers exist."""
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

source = SERVER.read_text(encoding="utf-8")
check("def _wifi_prepare_station()" in source, "Wi-Fi readiness helper missing")
check("def _wifi_readiness()" in source, "Wi-Fi readiness must not re-run the boot stack")
check("def _wifi_require_nm(" in source, "connect must refuse when NetworkManager is down")
check("def _wifi_ensure_ssid_visible(" in source, "connect must wait for NM to see the SSID")
check("Do not wait for a wlan netdev first" in source, "NM start must not require a radio first")
check("systemctl\", \"restart\", \"iwd\"" not in source, "web UI must not restart iwd")
check("systemctl restart iwd" not in source, "web UI must not restart iwd via shell")
check("nmcli" in source and '"wifi", "connect"' in source, "web UI must use nmcli connect")
check("refusing a false SSID list" in source, "must not list SSIDs when NM is down")
probe = (ROOT.parent / "build/includes/usr/local/sbin/bsafe-wifi-driver-probe-once").read_text(encoding="utf-8")
check("rfkill unblock wifi" in probe, "driver probe must unblock wifi")
check("systemctl restart iwd" not in probe, "driver probe must not restart iwd")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
