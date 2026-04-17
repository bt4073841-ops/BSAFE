#!/usr/bin/env python3
"""
Capture BSAFE Agent (bsafe_ui) window screenshots for user documentation.

Requires: pywinauto, Pillow (install into tools/.venv).

Typical use (must use tools/.venv Python, not plain ``py``):

  From F:\\BSAFE\\tools:
    .\\.venv\\Scripts\\python.exe .\\capture_bsafe_agent_screenshots.py

  From repo root:
    .\\tools\\.venv\\Scripts\\python.exe tools\\capture_bsafe_agent_screenshots.py

  With --exe:
    .\\.venv\\Scripts\\python.exe .\\capture_bsafe_agent_screenshots.py --exe "C:\\Program Files\\BSAFE\\bsafe_ui.exe"

Install deps once:
    .\\.venv\\Scripts\\pip.exe install -r requirements-doc-capture.txt

Outputs PNGs under docs/user/images/ and copies the same files to
licensing-php/public/images/docs/ for the portal /docs page.

Nav uses AutomationProperties.AutomationId ``nav_{key}`` (e.g. ``nav_plans``
for Backup) plus Name; see MainWindow.Helpers.cs.

Nav order: Backup, Recover, Reports, Manage, License, Logs, About

Sub-menu navigation clicks action cards by their title text (e.g. "Locations",
"Plan", "List", "Connection Settings", "Report Selections") and UI toggle
buttons (e.g. "Events", "Raw") found in the UIA tree.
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


def _find_agent_hwnd() -> int | None:
    """Find BSAFE Agent window handle via Win32 EnumWindows."""
    user32 = ctypes.windll.user32
    results: list[int] = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def enum_cb(hwnd, lparam):
        if user32.IsWindowVisible(hwnd):
            buf = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(hwnd, buf, 256)
            if buf.value == "BSAFE Agent":
                results.append(int(hwnd))
        return True

    user32.EnumWindows(enum_cb, 0)
    return results[0] if results else None


def _connect_or_start(app_cls, exe: Path | None, timeout: int):
    if exe and exe.is_file():
        print(f"Starting {exe} ...", flush=True)
        try:
            app = app_cls(backend="uia").start(str(exe), timeout=timeout)
            spec = app.window(title_re="^BSAFE Agent$")
            spec.wait("exists", timeout=timeout)
            _sleep(0.75)
            try:
                spec.set_focus()
            except Exception:
                pass
            print("Connected.", flush=True)
            return spec
        except Exception:
            print("Start failed, trying handle fallback...", flush=True)

    print(f"Connecting to BSAFE Agent (up to {timeout}s) ...", flush=True)

    # Try pywinauto title match first
    try:
        app = app_cls(backend="uia").connect(title_re="^BSAFE Agent$", timeout=min(10, timeout))
        spec = app.window(title_re="^BSAFE Agent$")
        spec.wait("exists", timeout=10)
        _sleep(0.75)
        try:
            spec.set_focus()
        except Exception:
            pass
        print("Connected via title match.", flush=True)
        return spec
    except Exception:
        pass

    # Fallback: find window handle via Win32 and connect by handle
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        hwnd = _find_agent_hwnd()
        if hwnd:
            app = app_cls(backend="uia").connect(handle=hwnd, timeout=timeout)
            spec = app.window(handle=hwnd)
            _sleep(0.75)
            try:
                spec.set_focus()
            except Exception:
                pass
            print(f"Connected via window handle ({hwnd}).", flush=True)
            return spec
        _sleep(1.0)

    raise RuntimeError("Could not find BSAFE Agent window.")


def _find_nav_wrapper(root, auto_id: str | None, label: str):
    """Walk the live UIA tree under the main window."""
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


def _find_by_text(root, text: str):
    """Find a clickable element (button or border) whose child has matching text."""
    for w in root.iter_descendants():
        try:
            info = w.element_info
            name = (info.name or "").strip()
            if name == text:
                ct = info.control_type or ""
                if ct in ("Button", "Custom", "Pane", ""):
                    return w
        except Exception:
            continue
    return None


def _find_card_by_title(root, title_text: str):
    """Find an action card by looking for a TextBlock with the title,
    then return its ancestor Border that is clickable."""
    for w in root.iter_descendants():
        try:
            info = w.element_info
            if (info.name or "").strip() == title_text:
                parent = w
                for _ in range(6):
                    try:
                        parent = parent.parent()
                        if parent is None:
                            break
                        pinfo = parent.element_info
                        ct = pinfo.control_type or ""
                        if ct in ("Custom", "Pane", "Group"):
                            return parent
                    except Exception:
                        break
                return w
        except Exception:
            continue
    return None


def _activate_nav_button(spec, label: str, auto_id: str | None, settle: float, find_timeout: float) -> None:
    """AutomationId or Name under main window; UIA Invoke first."""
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


def _click_element(spec, text: str, settle: float, find_timeout: float, use_card_search: bool = False) -> bool:
    """Click a sub-menu element by its text label. Returns True on success."""
    deadline = time.monotonic() + find_timeout
    while time.monotonic() < deadline:
        try:
            root = spec.wrapper_object()
            w = None
            if use_card_search:
                w = _find_card_by_title(root, text)
            if w is None:
                w = _find_by_text(root, text)
            if w is not None:
                try:
                    w.invoke()
                except Exception:
                    try:
                        w.click_input()
                    except Exception:
                        w.click()
                _sleep(settle)
                return True
        except Exception:
            pass
        _sleep(0.25)
    return False


def _click_back(spec, settle: float) -> bool:
    """Click the breadcrumb Back / Action link to return to landing."""
    root = spec.wrapper_object()
    for text in ("Action", "Back"):
        w = _find_by_text(root, text)
        if w is not None:
            try:
                w.invoke()
            except Exception:
                try:
                    w.click_input()
                except Exception:
                    w.click()
            _sleep(settle)
            return True
    return False


def _capture_printwindow(hwnd: int):
    """Capture top-level HWND via PrintWindow."""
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


def _copy_to_portal(src: Path, portal_images: Path, no_copy: bool) -> None:
    if not no_copy:
        portal_images.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, portal_images / src.name)
        print(f"  Copied to {portal_images / src.name}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture BSAFE Agent screenshots for docs.")
    parser.add_argument(
        "--exe",
        type=Path,
        default=None,
        help="Path to bsafe_ui.exe to start. If omitted, connects to an existing BSAFE Agent window.",
    )
    parser.add_argument("--timeout", type=int, default=45, help="Connect/start timeout (seconds).")
    parser.add_argument("--settle", type=float, default=1.5, help="Seconds after each nav click.")
    parser.add_argument(
        "--no-portal-copy",
        action="store_true",
        help="Do not copy PNGs to licensing-php/public/images/docs/.",
    )
    parser.add_argument(
        "--main-tabs-only",
        action="store_true",
        help="Only capture main nav tab landings (skip sub-menu screenshots).",
    )
    args = parser.parse_args()

    print("BSAFE Agent screenshot capture (loading UI Automation) ...", flush=True)

    try:
        from pywinauto import Application
        from pywinauto.timings import Timings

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

    find_timeout = float(max(5, args.timeout))
    settle = args.settle

    def snap(filename: str) -> None:
        out = user_images / filename
        _save(window_spec, out)
        print(f"  Wrote {out}")
        _copy_to_portal(out, portal_images, args.no_portal_copy)

    # ── Main nav tab landings ────────────────────────────────────────────

    main_tabs = [
        ("Backup", "nav_plans", "agent-backup-landing.png"),
        ("Recover", "nav_recover", "agent-recover-landing.png"),
        ("Reports", "nav_reports", "agent-reports-tab.png"),
        ("Manage", "nav_licensing", "agent-manage-tab.png"),
        ("License", "nav_license", "agent-license-tab.png"),
        ("Logs", "nav_output", "agent-logs-tab.png"),
        ("About", "nav_about", "agent-about-tab.png"),
    ]

    for nav_label, nav_aid, filename in main_tabs:
        try:
            print(f"  -> {nav_label} ...", flush=True)
            _activate_nav_button(window_spec, nav_label, nav_aid, settle, find_timeout)
            snap(filename)
        except Exception as e:
            print(f"WARN: skipped {filename}: {e}", file=sys.stderr)

    if args.main_tabs_only:
        print("Done (main tabs only).")
        return 0

    # ── Backup sub-menus ─────────────────────────────────────────────────

    print("\n=== Backup sub-menus ===", flush=True)

    # Navigate to Backup landing first
    try:
        _activate_nav_button(window_spec, "Backup", "nav_plans", settle, find_timeout)
    except Exception:
        pass

    # Backup > Locations
    try:
        print("  -> Backup > Locations ...", flush=True)
        if _click_element(window_spec, "Locations", settle + 0.5, find_timeout, use_card_search=True):
            snap("agent-backup-locations.png")
            _click_back(window_spec, settle)
        else:
            print("WARN: could not click Locations card", file=sys.stderr)
    except Exception as e:
        print(f"WARN: skipped agent-backup-locations.png: {e}", file=sys.stderr)

    # Backup > Plan (page 0)
    try:
        print("  -> Backup > Plan (editor) ...", flush=True)
        if _click_element(window_spec, "Plan", settle + 0.5, find_timeout, use_card_search=True):
            snap("agent-backup-plan-editor.png")
            # Try to click Continue to get page 1
            _sleep(0.5)
            if _click_element(window_spec, "Continue", 1.5, 5):
                print("  -> Backup > Plan (page 2: advanced) ...", flush=True)
                snap("agent-backup-plan-advanced.png")
            _click_back(window_spec, settle)
            _click_back(window_spec, settle)
        else:
            print("WARN: could not click Plan card", file=sys.stderr)
    except Exception as e:
        print(f"WARN: skipped agent-backup-plan-editor.png: {e}", file=sys.stderr)

    # Backup > List (plans list)
    try:
        print("  -> Backup > List (backup plans) ...", flush=True)
        if _click_element(window_spec, "List", settle + 1.0, find_timeout, use_card_search=True):
            snap("agent-backup-plans-list.png")
            _click_back(window_spec, settle)
        else:
            print("WARN: could not click List card", file=sys.stderr)
    except Exception as e:
        print(f"WARN: skipped agent-backup-plans-list.png: {e}", file=sys.stderr)

    # ── Recover sub-menus ────────────────────────────────────────────────

    print("\n=== Recover sub-menus ===", flush=True)

    # Recover is already captured as landing (Browse Files / Restore to Image / Bare Metal cards)

    # ── Reports sub-menus ────────────────────────────────────────────────

    print("\n=== Reports sub-menus ===", flush=True)

    try:
        _activate_nav_button(window_spec, "Reports", "nav_reports", settle, find_timeout)
    except Exception:
        pass

    # Reports > Connection Settings
    try:
        print("  -> Reports > Connection Settings ...", flush=True)
        if _click_element(window_spec, "Connection Settings", settle + 0.5, find_timeout, use_card_search=True):
            snap("agent-reports-connection.png")
            _click_back(window_spec, settle)
        else:
            print("WARN: could not click Connection Settings card", file=sys.stderr)
    except Exception as e:
        print(f"WARN: skipped agent-reports-connection.png: {e}", file=sys.stderr)

    # Reports > Report Selections
    try:
        print("  -> Reports > Report Selections ...", flush=True)
        if _click_element(window_spec, "Report Selections", settle + 0.5, find_timeout, use_card_search=True):
            snap("agent-reports-selections.png")
            _click_back(window_spec, settle)
        else:
            print("WARN: could not click Report Selections card", file=sys.stderr)
    except Exception as e:
        print(f"WARN: skipped agent-reports-selections.png: {e}", file=sys.stderr)

    # ── Logs sub-views ───────────────────────────────────────────────────

    print("\n=== Logs sub-views ===", flush=True)

    try:
        _activate_nav_button(window_spec, "Logs", "nav_output", settle, find_timeout)
    except Exception:
        pass

    # Logs > Events view (default)
    try:
        print("  -> Logs > Events view ...", flush=True)
        _click_element(window_spec, "Events", 0.5, 5)
        snap("agent-logs-events.png")
    except Exception as e:
        print(f"WARN: skipped agent-logs-events.png: {e}", file=sys.stderr)

    # Logs > Raw view
    try:
        print("  -> Logs > Raw view ...", flush=True)
        if _click_element(window_spec, "Raw", settle, 5):
            snap("agent-logs-raw.png")
            _click_element(window_spec, "Events", 0.5, 5)
        else:
            print("WARN: could not click Raw toggle", file=sys.stderr)
    except Exception as e:
        print(f"WARN: skipped agent-logs-raw.png: {e}", file=sys.stderr)

    print("\nDone.")
    print("\nManual captures still needed:")
    print("  - agent-backup-tab.png (Backup > Plan or List deeper view with data)")
    print("  - agent-recover-repo-browser.png (Recover > Browse Files > Repo browser window)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
