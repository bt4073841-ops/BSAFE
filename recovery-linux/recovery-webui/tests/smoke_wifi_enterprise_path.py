#!/usr/bin/env python3
"""Smoke test: enterprise Wi-Fi / DHCP pathway helpers exist in server.py."""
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


check(hasattr(server, "_ensure_wifi_dns_ready"), "_ensure_wifi_dns_ready missing")
check(hasattr(server, "_ensure_iwd_main_conf"), "_ensure_iwd_main_conf missing")
check(server._peap_phase2_iwd_method("MSCHAPV2") == "MSCHAPV2", "PEAP phase2 mapping failed")

source = SERVER.read_text(encoding="utf-8")
check("_wifi_wait_for_ipv4(iface, 90.0, reconnect_ssid=ssid)" in source, "enterprise DHCP wait not 90s")

main_conf = (ROOT.parent / "build/includes/etc/iwd/main.conf").read_text(encoding="utf-8")
check("NameResolvingService=resolvconf" in main_conf, "iwd main.conf should use resolvconf DNS")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
