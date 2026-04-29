#!/usr/bin/env python3
"""Smoke test: confirm the CLI panel and other capped regions scale with the window."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1] / "static"
css = (ROOT / "style.css").read_text(encoding="utf-8")
js = (ROOT / "app.js").read_text(encoding="utf-8")

errors = []


def must_contain(haystack, needle, label):
    if needle not in haystack:
        errors.append(f"missing in {label}: {needle!r}")


def must_not_contain(haystack, needle, label):
    if needle in haystack:
        errors.append(f"unexpected in {label}: {needle!r}")


# CLI panel must be a flex column overriding the generic .panel overflow.
must_contain(css, "#panel-commandline {", "style.css")
panel_block = css.split("#panel-commandline {", 1)[1].split("}", 1)[0]
must_contain(panel_block, "flex-direction: column", "#panel-commandline rule")
must_contain(panel_block, "overflow: hidden", "#panel-commandline rule")

# CLI shell becomes flex 1 inside the panel.
shell_block = css.split("#panel-commandline > .cli-shell {", 1)[1].split("}", 1)[0]
must_contain(shell_block, "flex: 1 1 auto", "#panel-commandline > .cli-shell rule")
must_contain(shell_block, "min-height: 0", "#panel-commandline > .cli-shell rule")

# cli-scroll must grow, no static cap left over.
scroll_block = css.split(".cli-scroll {", 1)[1].split("}", 1)[0]
must_not_contain(scroll_block, "max-height", ".cli-scroll rule")
must_contain(scroll_block, "flex: 1 1 auto", ".cli-scroll rule")
must_contain(scroll_block, "min-height: 12rem", ".cli-scroll rule")

# Result-card pre, fs-list, mono-block scaled all use clamp(...vh...).
must_contain(css, "max-height: clamp(8rem, 30vh, 28rem)", "style.css")
must_contain(css, "max-height: clamp(12rem, 50vh, 38rem)", "style.css")
must_contain(css, ".mono-block--scaled", "style.css")
must_contain(css, "max-height: clamp(10rem, 36vh, 32rem)", "style.css")

# JS no longer pins inline maxHeight on result blocks.
must_not_contain(js, 'pre.style.maxHeight = "16rem"', "app.js")
must_not_contain(js, 'pre.style.maxHeight = "18rem"', "app.js")
must_contain(js, "mono-block mono-block--scaled", "app.js")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
