#!/bin/bash
# Audit W13.C: generate a CycloneDX 1.5 SBOM for the recovery-linux ISO.
#
# Inputs:  $1 = path to the live filesystem squashfs (filesystem.squashfs[.lz4]).
#          $2 = path to the produced ISO (used only for top-level component name + SHA-256).
#          $3 = output path for the SBOM JSON (e.g. .../bsafe-recovery-iso.cdx.json).
#
# What it does:
#   * unsquashfs the dpkg status file from the live rootfs into a temp dir.
#   * Parse Package + Version + Architecture + Source + Maintainer for every
#     installed package.
#   * Emit a CycloneDX 1.5 JSON SBOM with one component per package, plus a
#     top-level component for the ISO itself with serialNumber and SHA-256.
#
# Why CycloneDX 1.5 and not syft: live-build chroots are gone by the time we
# get here (lb_clean removes them) and we don't want to install Go on the
# build host just to run syft. The squashfs is the source of truth and dpkg
# status is the only thing we need; this script is dependency-free apart from
# unsquashfs + python3 (already required by the build).
#
# This is a "best-effort, machine-readable" SBOM. It is *not* a substitute for
# a full SCA scan against CVE feeds; it is the bill of materials the customer's
# own scanner will consume.
set -euo pipefail

if [ $# -ne 3 ]; then
  echo "usage: $0 <squashfs> <iso> <out.cdx.json>" >&2
  exit 2
fi

SQFS="$1"
ISO="$2"
OUT="$3"

if ! command -v unsquashfs >/dev/null 2>&1; then
  echo "WARNING: unsquashfs not found; SBOM not generated." >&2
  exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
  echo "WARNING: python3 not found; SBOM not generated." >&2
  exit 0
fi

if [ ! -f "$SQFS" ]; then
  echo "WARNING: squashfs not found at $SQFS; SBOM not generated." >&2
  exit 0
fi

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# Extract just dpkg status (small file) from the squashfs. Try both common layouts.
EXTRACTED=""
for pfx in '' 'squashfs-root/'; do
  unsquashfs -q -d "$TMP/x_$pfx" "$SQFS" "${pfx}var/lib/dpkg/status" 2>/dev/null || true
  candidate=$(find "$TMP/x_$pfx" -type f -path '*var/lib/dpkg/status' 2>/dev/null | head -1 || true)
  if [ -n "$candidate" ]; then
    EXTRACTED="$candidate"
    break
  fi
done

if [ -z "$EXTRACTED" ] || [ ! -f "$EXTRACTED" ]; then
  echo "WARNING: var/lib/dpkg/status not found in $SQFS; SBOM not generated." >&2
  exit 0
fi

ISO_SHA=""
ISO_SIZE=0
if [ -f "$ISO" ]; then
  if command -v sha256sum >/dev/null 2>&1; then
    ISO_SHA=$(sha256sum "$ISO" | awk '{print $1}')
  fi
  ISO_SIZE=$(stat -c '%s' "$ISO" 2>/dev/null || echo 0)
fi

ISO_NAME=$(basename "$ISO" 2>/dev/null || echo "bsafe-recovery.iso")
SERIAL="urn:uuid:$(python3 -c 'import uuid; print(uuid.uuid4())')"
NOW=$(date -u +'%Y-%m-%dT%H:%M:%SZ')

DPKG="$EXTRACTED" \
  ISO_NAME="$ISO_NAME" \
  ISO_SHA="$ISO_SHA" \
  ISO_SIZE="$ISO_SIZE" \
  SERIAL="$SERIAL" \
  NOW="$NOW" \
  python3 - <<'PY' >"$OUT"
import json, os, re, sys

def parse_dpkg_status(path):
    pkgs = []
    cur = {}
    last_key = None
    with open(path, 'r', encoding='utf-8', errors='replace') as f:
        for line in f:
            line = line.rstrip('\n')
            if not line:
                if cur:
                    pkgs.append(cur)
                    cur = {}
                last_key = None
                continue
            if line.startswith(' ') or line.startswith('\t'):
                # continuation of last field; we ignore for SBOM purposes
                continue
            m = re.match(r'^([A-Za-z\-]+):\s*(.*)$', line)
            if not m:
                continue
            key, val = m.group(1), m.group(2)
            cur[key] = val
            last_key = key
        if cur:
            pkgs.append(cur)
    # Only "installed" packages (Status: ... installed)
    out = []
    for p in pkgs:
        if 'Status' not in p:
            continue
        if 'install ok installed' not in p['Status']:
            continue
        out.append(p)
    return out

pkgs = parse_dpkg_status(os.environ['DPKG'])

components = []
for p in pkgs:
    name = p.get('Package', '').strip()
    if not name:
        continue
    version = p.get('Version', '').strip()
    arch = p.get('Architecture', '').strip()
    purl_arch = arch or 'all'
    purl = f"pkg:deb/debian/{name}@{version}?arch={purl_arch}" if version else f"pkg:deb/debian/{name}?arch={purl_arch}"
    comp = {
        "type": "library",
        "name": name,
        "version": version,
        "purl": purl,
    }
    src = p.get('Source')
    if src:
        comp["properties"] = [{"name": "deb:source", "value": src.split(' ')[0]}]
    maint = p.get('Maintainer')
    if maint:
        comp["supplier"] = {"name": maint}
    components.append(comp)

# Top-level component: the ISO itself.
top = {
    "type": "operating-system",
    "name": os.environ.get('ISO_NAME') or "bsafe-recovery.iso",
    "description": "BSAFE recovery live ISO (Debian/Ubuntu live-build).",
    "bom-ref": "pkg:bsafe/recovery-iso",
}
iso_sha = os.environ.get('ISO_SHA') or ''
if iso_sha:
    top["hashes"] = [{"alg": "SHA-256", "content": iso_sha}]
iso_size = os.environ.get('ISO_SIZE') or '0'
if iso_size and iso_size != '0':
    top.setdefault("properties", []).append({"name": "iso:bytes", "value": iso_size})

doc = {
    "bomFormat": "CycloneDX",
    "specVersion": "1.5",
    "serialNumber": os.environ['SERIAL'],
    "version": 1,
    "metadata": {
        "timestamp": os.environ['NOW'],
        "tools": [{
            "vendor": "BSAFE",
            "name": "recovery-linux/build/generate-sbom.sh",
            "version": "1.0",
        }],
        "component": top,
    },
    "components": components,
}

json.dump(doc, sys.stdout, indent=2, ensure_ascii=False)
sys.stdout.write('\n')
PY

echo "== BSAFE: wrote SBOM ($(grep -c '\"name\":' "$OUT" 2>/dev/null || echo '?') components) -> $OUT"
