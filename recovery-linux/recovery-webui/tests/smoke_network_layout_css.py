#!/usr/bin/env python3
"""Smoke test: network cards do not collapse text/buttons in the kiosk window."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1] / "static"
css = (ROOT / "style.css").read_text(encoding="utf-8")

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check("`   margin-top: auto;" not in css, "stray backtick before network card margin rule")

net_actions = css.split(".net-card__actions {", 1)[1].split("}", 1)[0]
check("margin-top: auto" in net_actions, "network card actions are not pushed to card bottom")

progress = css.split(".net-wifi-progress {", 1)[1].split("}", 1)[0]
check("display: grid" in progress, "wifi progress card should use grid, not one-line flex")
check("grid-template-columns: 2rem minmax(0, 1fr)" in progress, "wifi progress message column is not flexible")

title = css.split(".net-wifi-progress__title {", 1)[1].split("}", 1)[0]
check("overflow-wrap: anywhere" in title, "wifi progress title cannot wrap long errors")
check("white-space: nowrap" not in title, "wifi progress title still refuses to wrap")

sub = css.split(".net-wifi-progress__sub {", 1)[1].split("}", 1)[0]
check("word-break: normal" in sub, "wifi progress subtitle may break into one-letter columns")

actions = css.split(".net-wifi-progress__actions {", 1)[1].split("}", 1)[0]
check("grid-column: 1 / -1" in actions, "wifi progress actions should sit below the message")
check("flex-wrap: wrap" in actions, "wifi progress action buttons cannot wrap")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
