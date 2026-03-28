#!/usr/bin/env python3
"""
Capture BSAFE Agent (bsafe_ui) window screenshots for user documentation.

Requires: pywinauto, Pillow (install into tools/.venv).

Typical use (must use tools/.venv Python, not plain ``py``):

  From D:\\BSAFE\\tools:
    .\\.venv\\Scripts\\python.exe .\\capture_bsafe_agent_screenshots.py

  From repo root:
    .\\tools\\.venv\\Scripts\\python.exe tools\\capture_bsafe_agent_screenshots.py

  With --exe:
    .\\.venv\\Scripts\\python.exe .\\capture_bsafe_agent_screenshots.py --exe "C:\\Program Files\\BSAFE\\bsafe_ui.exe"

Install deps once:
    .\\.venv\\Scripts\\pip.exe install -r requirements-doc-capture.txt

Outputs PNGs under docs/user/images/ and copies the same files to
licensing-php/public/images/docs/ for the portal /docs page.

Does not produce agent-backup-tab.png: open Backup → Plan or List, screenshot
manually (see docs/user/images/README.md).

Nav uses AutomationProperties.AutomationId ``nav_{key}`` (e.g. ``nav_plans``
for Backup) plus Name; see MainWindow.Helpers.cs. Rebuild bsafe_ui so the
script can find controls; it falls back to Name-only for older builds.

Nav order: Backup, Recover, Reports, Manage, License, Logs, About
"""

from __future__ import annotations

import argparse
import ctypes
import shutil
import sys
import time
from ctypes import wintypes
from pathlib import Path


def _repo_root() -> Path:
    return Path(__file__).resolve().parent.parent


def _sleep(s: float) -> None:
    time.sleep(s)


def _connect_or_start(app_cls, exe: Path | None, timeout: int):
    if exe and exe.is_file():
        print(f"Starting {exe} …", flush=True)
        app = app_cls(backend="uia").start(str(exe), timeout=timeout)
    else:
        print(f"Connecting to BSAFE Agent (up to {timeout}s) …", flush=True)
        app = app_cls(backend="uia").connect(title_re="^BSAFE Agent$", timeout=timeout)
    spec = app.window(title_re="^BSAFE Agent$")
    # WPF often reports visibility late; "exists" avoids long flaky waits.
    spec.wait("exists", timeout=timeout)
    _sleep(0.75)
    try:
        spec.set_focus()
    except Exception:
        pass
    print("Connected.", flush=True)
    # Keep WindowSpecification: UIAWrapper has no child_window(); spec does.
    return spec


def _find_nav_wrapper(root, auto_id: str | None, label: str):
    """
    Walk the live UIA tree under the main window. pywinauto's default child lookup
    uses visible_only=True and strict control_type; WPF nav often fails that path.
    """
    name_btn: list = []
    name_any: list = []
    for w in root.iter_descendants():
        try:
            info = w.element_info
            if auto_id and (info.automation_id or "").strip() == auto_id:
                return w
            if label and (info.name or "").strip() == label:
                ct = info.control_type or ""
                if ct == "Button":
                    name_btn.append(w)
                else:
                    name_any.append(w)
        except Exception:
            continue
    if name_btn:
        return name_btn[0]
    if name_any:
        return name_any[0]
    return None


def _activate_nav_button(spec, label: str, auto_id: str | None, settle: float, find_timeout: float) -> None:
    """AutomationId or Name under main window; UIA Invoke first (avoids SendInput hangs)."""
    deadline = time.monotonic() + find_timeout
    last_err: Exception | None = None
    while time.monotonic() < deadline:
        try:
            root = spec.wrapper_object()
            w = _find_nav_wrapper(root, auto_id, label)
            if w is not None:
                try:
                    w.invoke()
                except Exception:
                    w.click_input()
                _sleep(settle)
                return
        except Exception as e:
            last_err = e
        _sleep(0.25)
    raise RuntimeError(f"Could not activate nav {label!r}: timed out") from last_err


def _capture_printwindow(hwnd: int):
    """Capture top-level HWND via PrintWindow (often more reliable than ImageGrab for WPF)."""
    try:
        from PIL import Image
    except ImportError:
        return None

    user32 = ctypes.windll.user32
    gdi32 = ctypes.windll.gdi32

    PW_RENDERFULLCONTENT = 0x00000002

    rect = wintypes.RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(rect)):
        return None
    w = rect.right - rect.left
    h = rect.bottom - rect.top
    if w <= 0 or h <= 0:
        return None

    hwnd_dc = user32.GetWindowDC(hwnd)
    if not hwnd_dc:
        return None
    mfc_dc = None
    hbmp = None
    try:
        mfc_dc = gdi32.CreateCompatibleDC(hwnd_dc)
        if not mfc_dc:
            return None
        hbmp = gdi32.CreateCompatibleBitmap(hwnd_dc, w, h)
        if not hbmp:
            return None
        old = gdi32.SelectObject(mfc_dc, hbmp)
        ok = user32.PrintWindow(hwnd, mfc_dc, PW_RENDERFULLCONTENT)
        gdi32.SelectObject(mfc_dc, old)
        if not ok:
            return None
        size = w * h * 4
        buf = ctypes.create_string_buffer(size)
        if gdi32.GetBitmapBits(hbmp, size, buf) == 0:
            return None
        return Image.frombuffer("RGB", (w, h), buf, "raw", "BGRX", 0, 1)
    finally:
        if hbmp:
            gdi32.DeleteObject(hbmp)
        if mfc_dc:
            gdi32.DeleteDC(mfc_dc)
        user32.ReleaseDC(hwnd, hwnd_dc)


def _save(spec, dest: Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    wrapper = spec.wrapper_object()
    hwnd = int(wrapper.handle)
    img = _capture_printwindow(hwnd)
    if img is None:
        img = wrapper.capture_as_image()
    if img is None:
        raise RuntimeError("Screenshot failed (PrintWindow and capture_as_image returned nothing).")
    img.save(str(dest))


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture BSAFE Agent screenshots for docs.")
    parser.add_argument(
        "--exe",
        type=Path,
        default=None,
        help="Path to bsafe_ui.exe to start. If omitted, connects to an existing BSAFE Agent window.",
    )
    parser.add_argument("--timeout", type=int, default=45, help="Connect/start timeout (seconds).")
    parser.add_argument("--settle", type=float, default=1.0, help="Seconds after each nav click.")
    parser.add_argument(
        "--no-portal-copy",
        action="store_true",
        help="Do not copy PNGs to licensing-php/public/images/docs/.",
    )
    args = parser.parse_args()

    print("BSAFE Agent screenshot capture (loading UI Automation) …", flush=True)

    try:
        from pywinauto import Application
        from pywinauto.timings import Timings

        # Cap how long lazy lookups wait for controls (avoids feeling "stuck").
        Timings.window_find_timeout = min(15.0, float(args.timeout))
    except ImportError:
        venv_py = Path(__file__).resolve().parent / ".venv" / "Scripts" / "python.exe"
        print("ERROR: pywinauto is not installed for this Python interpreter.", file=sys.stderr)
        print(f"  You ran: {sys.executable}", file=sys.stderr)
        if venv_py.is_file():
            print("  Use the project venv instead, for example:", file=sys.stderr)
            print(f'    "{venv_py}" "{Path(__file__).resolve()}"', file=sys.stderr)
            print('  Or: .\\.venv\\Scripts\\pip.exe install -r requirements-doc-capture.txt', file=sys.stderr)
        else:
            print("  Install: pip install pywinauto Pillow", file=sys.stderr)
        return 2

    root = _repo_root()
    user_images = root / "docs" / "user" / "images"
    portal_images = root / "licensing-php" / "public" / "images" / "docs"

    try:
        window_spec = _connect_or_start(Application, args.exe, args.timeout)
    except Exception as e:
        print("ERROR: Could not connect or start BSAFE Agent.", file=sys.stderr)
        print(str(e), file=sys.stderr)
        print("Tip: Run bsafe_ui.exe first, or pass --exe to the installed path.", file=sys.stderr)
        return 1

    # (display name, AutomationId suffix from NavBtn key "nav_{key}", output file)
    sequence = [
        ("Backup", "nav_plans", "agent-backup-landing.png"),
        ("Recover", "nav_recover", "agent-recover-landing.png"),
        ("Reports", "nav_reports", "agent-reports-tab.png"),
        ("Manage", "nav_licensing", "agent-manage-tab.png"),
        ("License", "nav_license", "agent-license-tab.png"),
        ("Logs", "nav_output", "agent-logs-tab.png"),
        ("About", "nav_about", "agent-about-tab.png"),
    ]

    # Do not cap below --timeout; 15s was too short on slow or busy UIA trees.
    find_timeout = float(max(5, args.timeout))
    for nav_label, nav_aid, filename in sequence:
        try:
            print(f"  → {nav_label} …", flush=True)
            _activate_nav_button(window_spec, nav_label, nav_aid, args.settle, find_timeout)
            out = user_images / filename
            _save(window_spec, out)
            print(f"Wrote {out}")
            if not args.no_portal_copy:
                portal_images.mkdir(parents=True, exist_ok=True)
                shutil.copy2(out, portal_images / filename)
                print(f"Copied to {portal_images / filename}")
        except Exception as e:
            print(f"WARN: skipped {filename}: {e}", file=sys.stderr)

    print("Done.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
