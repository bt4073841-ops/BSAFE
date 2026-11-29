#!/usr/bin/env python3
"""
Patch /usr/lib/live/build/lb_binary_grub2 so fail-safe GRUB entries are omitted when
LB_BOOTAPPEND_FAILSAFE is unset, empty, or "none".

Stock live-build uses:
  if [ "${LB_BOOTAPPEND_FAILSAFE}" != "none" ]
which is TRUE when the variable is empty (the default), so both fail-safe menu lines are
still emitted. We replace that with a -n guard everywhere, and wrap the per-kernel fail-safe
Grub_live_entry in the same conditional block.

Idempotent: if the BSAFE marker is already present, exit 0.
"""
from __future__ import annotations

import sys

MARKER = "# BSAFE: per-kernel failsafe menu gated on LB_BOOTAPPEND_FAILSAFE"

# Stock live-build: empty LB_BOOTAPPEND_FAILSAFE still generates fail-safe entries.
OLD_IF = 'if [ "${LB_BOOTAPPEND_FAILSAFE}" != "none" ]'
NEW_IF = 'if [ -n "${LB_BOOTAPPEND_FAILSAFE}" ] && [ "${LB_BOOTAPPEND_FAILSAFE}" != "none" ]'

OLD = (
    '\tGrub_live_entry "live, kernel ${VERSION}" "$(basename ${DESTDIR_LIVE})/$(basename ${KERNEL})"'
    ' "$(basename ${DESTDIR_LIVE})/initrd.img-${VERSION}"\n'
    '\tGrub_live_entry "live, kernel ${VERSION} (fail-safe mode)" "$(basename ${DESTDIR_LIVE})/$(basename ${KERNEL})"'
    ' "$(basename ${DESTDIR_LIVE})/initrd.img-${VERSION}" "${LB_BOOTAPPEND_FAILSAFE}"\n'
)

NEW = (
    '\tGrub_live_entry "live, kernel ${VERSION}" "$(basename ${DESTDIR_LIVE})/$(basename ${KERNEL})"'
    ' "$(basename ${DESTDIR_LIVE})/initrd.img-${VERSION}"\n'
    f'\t{MARKER}\n'
    f'\t{NEW_IF}\n'
    "\tthen\n"
    '\t\tGrub_live_entry "live, kernel ${VERSION} (fail-safe mode)" "$(basename ${DESTDIR_LIVE})/$(basename ${KERNEL})"'
    ' "$(basename ${DESTDIR_LIVE})/initrd.img-${VERSION}" "${LB_BOOTAPPEND_FAILSAFE}"\n'
    "\tfi\n"
)


def main() -> None:
    if len(sys.argv) < 2:
        sys.stderr.write("usage: patch_lb_binary_grub2_nofailsafe.py /path/to/lb_binary_grub2\n")
        sys.exit(2)
    path = sys.argv[1]
    with open(path, encoding="utf-8", errors="replace") as f:
        data = f.read()
    if MARKER in data:
        return
    if OLD_IF not in data:
        sys.stderr.write(
            f"patch_lb_binary_grub2_nofailsafe: expected fail-safe if-line not found in {path}\n"
        )
        sys.exit(1)
    data = data.replace(OLD_IF, NEW_IF)
    if OLD not in data:
        sys.stderr.write(
            "patch_lb_binary_grub2_nofailsafe: expected for-loop Grub_live_entry pair not found "
            f"in {path} (live-build version mismatch?)\n"
        )
        sys.exit(1)
    data = data.replace(OLD, NEW, 1)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(data)


if __name__ == "__main__":
    main()
