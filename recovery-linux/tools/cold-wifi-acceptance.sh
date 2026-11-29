#!/usr/bin/env bash
# Run on the live recovery stick (tty1) after a cold boot.
# Exit 0 only when NetworkManager is up and a wifi device has IPv4.
set -eu
fail=0
say() { printf '%s\n' "$*"; }

say "== BSAFE cold Wi-Fi acceptance =="
if ! command -v nmcli >/dev/null 2>&1; then
  say "FAIL: nmcli missing"
  exit 1
fi
nm_state=$(systemctl is-active NetworkManager 2>/dev/null || true)
say "NetworkManager: ${nm_state:-unknown}"
if [ "$nm_state" != "active" ]; then
  say "FAIL: NetworkManager not active"
  fail=1
fi
iface=$(nmcli -t -f DEVICE,TYPE,STATE device status 2>/dev/null | awk -F: '$2=="wifi"{print $1; exit}' || true)
say "wifi device: ${iface:-none}"
if [ -z "${iface:-}" ]; then
  say "FAIL: no wifi device (check /run/bsafe-wifi-driver-probe.log)"
  fail=1
else
  ips=$(ip -4 -o addr show dev "$iface" 2>/dev/null | awk '{print $4}' | tr '\n' ' ' || true)
  say "IPv4: ${ips:-none}"
  if [ -z "${ips:-}" ]; then
    say "FAIL: no IPv4 — use menu Network → Scan and connect, then re-run"
    fail=1
  fi
fi
ssid=$(nmcli -t -f GENERAL.CONNECTION device show "${iface:-lo}" 2>/dev/null | awk -F: 'NR==1{print $2}' || true)
say "connection: ${ssid:---}"
if [ "$fail" -ne 0 ]; then
  say "RESULT: FAIL"
  exit 1
fi
say "RESULT: PASS (Wi-Fi online)"
exit 0
