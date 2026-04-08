#!/usr/bin/env python3
"""
Patch /usr/lib/live/build/lb_binary_syslinux for Ubuntu live + LB_SYSLINUX_THEME=live-build.

Stock live-build assumes gfxboot-theme-ubuntu and an unconditional bootlogo cpio step; both break
on Ubuntu 24.04+ without gfxboot. Idempotent if run on already-patched copy (caller restores from
.bsafe-noble-orig first).
"""
from __future__ import annotations

import sys


def _patch(data: str) -> str:
    old1 = (
        '\t\tcase "${LB_MODE}" in\n'
        '\t\t\tubuntu)\n'
        '\t\t\t\tChroot chroot "tar xfz /usr/share/gfxboot-theme-ubuntu/bootlogo.tar.gz -C /root/$(basename ${_SOURCE}).tmp"\n'
        '\t\t\t\t;;\n'
        '\t\tesac\n'
    )
    new1 = (
        '\t\tcase "${LB_MODE}" in\n'
        '\t\t\tubuntu)\n'
        '\t\t\t\tif [ "${LB_SYSLINUX_THEME}" != "live-build" ]\n'
        '\t\t\t\tthen\n'
        '\t\t\t\t\tChroot chroot "tar xfz /usr/share/gfxboot-theme-ubuntu/bootlogo.tar.gz -C /root/$(basename ${_SOURCE}).tmp"\n'
        '\t\t\t\tfi\n'
        '\t\t\t\t;;\n'
        '\t\tesac\n'
    )
    if old1 not in data:
        sys.stderr.write(
            "patch_lb_binary_syslinux_noble: ubuntu Chroot gfxboot block not found "
            "(unexpected live-build version?)\n"
        )
        sys.exit(1)
    data = data.replace(old1, new1, 1)

    old2 = (
        '\t\tcase "${LB_MODE}" in\n'
        '\t\t\tubuntu)\n'
        '\t\t\t\ttar xfz /usr/share/gfxboot-theme-ubuntu/bootlogo.tar.gz -C ${_TARGET}\n'
        '\t\t\t\t;;\n'
        '\t\tesac\n'
    )
    new2 = (
        '\t\tcase "${LB_MODE}" in\n'
        '\t\t\tubuntu)\n'
        '\t\t\t\tif [ "${LB_SYSLINUX_THEME}" != "live-build" ]\n'
        '\t\t\t\tthen\n'
        '\t\t\t\t\ttar xfz /usr/share/gfxboot-theme-ubuntu/bootlogo.tar.gz -C ${_TARGET}\n'
        '\t\t\t\tfi\n'
        '\t\t\t\t;;\n'
        '\t\tesac\n'
    )
    if old2 not in data:
        sys.stderr.write(
            "patch_lb_binary_syslinux_noble: ubuntu tar gfxboot block (non-chroot) not found\n"
        )
        sys.exit(1)
    data = data.replace(old2, new2, 1)

    old3 = (
        '# Hack around the removal of support in gfxboot for reading from outside\n'
        '# the bootlogo archive.  This makes customisation harder and is not ideal.\n'
        'tmpdir="$(mktemp -d)"\n'
        '(cd "$tmpdir" && cpio -i) < ${_TARGET}/bootlogo\n'
        'cp -a -f\t${_TARGET}/*.fnt \\\n'
        '\t\t${_TARGET}/*.hlp \\\n'
        '\t\t${_TARGET}/*.jpg \\\n'
        '\t\t${_TARGET}/*.pcx \\\n'
        '\t\t${_TARGET}/*.tr \\\n'
        '\t\t${_TARGET}/*.cfg \\\n'
        '\t\t$(test -e ${_TARGET}/lang && echo ${_TARGET}/lang) \\\n'
        '\t\t${_TARGET}/langlist \\\n'
        '\t\t"$tmpdir/" || true\n'
        '(cd "$tmpdir" && ls -1 | cpio --quiet -o) > ${_TARGET}/bootlogo\n'
        'rm -rf "$tmpdir"\n'
    )
    new3 = (
        '# Hack around the removal of support in gfxboot for reading from outside\n'
        '# the bootlogo archive.  This makes customisation harder and is not ideal.\n'
        'if [ -e "${_TARGET}/bootlogo" ]\n'
        'then\n'
        'tmpdir="$(mktemp -d)"\n'
        '(cd "$tmpdir" && cpio -i) < ${_TARGET}/bootlogo\n'
        'cp -a -f\t${_TARGET}/*.fnt \\\n'
        '\t\t${_TARGET}/*.hlp \\\n'
        '\t\t${_TARGET}/*.jpg \\\n'
        '\t\t${_TARGET}/*.pcx \\\n'
        '\t\t${_TARGET}/*.tr \\\n'
        '\t\t${_TARGET}/*.cfg \\\n'
        '\t\t$(test -e ${_TARGET}/lang && echo ${_TARGET}/lang) \\\n'
        '\t\t${_TARGET}/langlist \\\n'
        '\t\t"$tmpdir/" || true\n'
        '(cd "$tmpdir" && ls -1 | cpio --quiet -o) > ${_TARGET}/bootlogo\n'
        'rm -rf "$tmpdir"\n'
        'fi\n'
    )
    if old3 not in data:
        sys.stderr.write("patch_lb_binary_syslinux_noble: bootlogo cpio hack block not found\n")
        sys.exit(1)
    data = data.replace(old3, new3, 1)

    # Noble: librsvg2-bin ships rsvg-convert only; Chroot uses `env rsvg ...` so /usr/bin/rsvg must exist.
    old4 = "\t\t\t\tCheck_package chroot/usr/bin/rsvg librsvg2-bin\n"
    new4 = "\t\t\t\tCheck_package chroot/usr/bin/rsvg-convert librsvg2-bin\n"
    if old4 not in data:
        sys.stderr.write("patch_lb_binary_syslinux_noble: Check_package rsvg line not found\n")
        sys.exit(1)
    data = data.replace(old4, new4, 1)

    old5 = (
        "\t\t\tlive-build)\n"
        "\t\t\t\tif [ ! -e /usr/bin/rsvg ]\n"
        "\t\t\t\tthen\n"
        "\t\t\t\t\t# librsvg2-bin\n"
        "\t\t\t\t\tEcho_error \"/usr/bin/rsvg - no such file\"\n"
        "\t\t\t\t\texit 1\n"
        "\t\t\t\tfi\n"
        "\t\t\t\t;;\n"
    )
    new5 = (
        "\t\t\tlive-build)\n"
        "\t\t\t\tif [ ! -e /usr/bin/rsvg-convert ]\n"
        "\t\t\t\tthen\n"
        "\t\t\t\t\t# librsvg2-bin\n"
        "\t\t\t\t\tEcho_error \"/usr/bin/rsvg-convert - no such file\"\n"
        "\t\t\t\t\texit 1\n"
        "\t\t\t\tfi\n"
        "\t\t\t\t;;\n"
    )
    if old5 not in data:
        sys.stderr.write("patch_lb_binary_syslinux_noble: non-chroot rsvg file check not found\n")
        sys.exit(1)
    data = data.replace(old5, new5, 1)

    old6 = (
        '\t\t\tChroot chroot "rsvg --format png --height 480 --width 640 splash.svg splash.png"\n'
    )
    new6 = (
        '\t\t\tChroot chroot "rsvg-convert -f png -h 480 -w 640 -o splash.png splash.svg"\n'
    )
    if old6 not in data:
        sys.stderr.write("patch_lb_binary_syslinux_noble: Chroot rsvg invocation not found\n")
        sys.exit(1)
    data = data.replace(old6, new6, 1)

    old7 = (
        '\t\t\trsvg --format png --height 480 --width 640 "${_TARGET}/splash.svg" "${_TARGET}/splash.png"\n'
    )
    new7 = (
        '\t\t\trsvg-convert -f png -h 480 -w 640 -o "${_TARGET}/splash.png" "${_TARGET}/splash.svg"\n'
    )
    if old7 not in data:
        sys.stderr.write("patch_lb_binary_syslinux_noble: host rsvg invocation not found\n")
        sys.exit(1)
    data = data.replace(old7, new7, 1)

    return data


def main() -> None:
    path = sys.argv[1]
    with open(path, encoding="utf-8", newline="") as f:
        data = f.read()
    out = _patch(data)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(out)


if __name__ == "__main__":
    main()
