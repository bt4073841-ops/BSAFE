#!/usr/bin/env python3
"""Smoke test: Network tab uses two cards, chips, and a single-row header."""
from pathlib import Path
import sys

STATIC = Path(__file__).resolve().parents[1] / "static"
css = (STATIC / "style.css").read_text(encoding="utf-8")
html = (STATIC / "index.html").read_text(encoding="utf-8")
js = (STATIC / "app.js").read_text(encoding="utf-8")

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check("`   margin-top: auto;" not in css, "stray backtick before network card margin rule")

net_actions = css.split(".net-card__actions {", 1)[1].split("}", 1)[0]
check("margin-top: auto" in net_actions, "network card actions are not pushed to card bottom")

grid = css.split(".net-grid {", 1)[1].split("}", 1)[0]
check("minmax(0, 1.2fr) minmax(0, 1fr)" in grid, "network grid should be Wi-Fi + Addresses columns")
check("auto-fill" not in grid, "network grid still auto-fills empty Ethernet column")

check(".net-chips {" in css, "wifi status chips container missing")
check(".net-chip {" in css, "wifi status chip style missing")
check(".net-wifi-progress {" not in css, "orphan wifi progress card CSS should be gone")

top = css.split(".top {", 1)[1].split("}", 1)[0]
check("flex-wrap: nowrap" in top, "header must stay on one row")

tabs = css.split(".tabs {", 1)[1].split("}", 1)[0]
check("flex-wrap: nowrap" in tabs, "tabs must stay on one row")

check('class="net-card__title">Ethernet</' not in html, "empty Ethernet card should be removed")
check('id="net-wifi-meta"' in html, "wifi chips host missing")
check("class=\"net-chips\"" in html, "wifi meta should be chips, not a paragraph")
check(".dialog-actions {" in css, "shared dialog footer style missing")
check('class="dialog-actions"' in html, "confirm/wifi dialogs should use dialog-actions")
check("void refreshWifiStatusHeader();" in js, "Network poll should refresh status, not rescan")
check("wifiHasAssociation" in js, "Disconnect should follow association, not only DHCP")
check('{ id: "disks", label: "Disks" }' in js, "header tab labels should be short")
check("function wireKioskInputFocusFix()" in js, "kiosk WebKit input unlock helper missing")
check("function releaseStuckDialogInert()" in js, "stuck dialog inert cleanup missing")
check('id === "commandline"' in js, "CLI tab should focus the command input")
check("caret-color: var(--text)" in css, "CLI/dialog inputs need a visible caret in WebKit")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
