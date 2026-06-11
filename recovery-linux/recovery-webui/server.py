#!/usr/bin/env python3
"""
Local recovery API and static files for BSAFE Linux recovery.
Spawns /usr/bin/bsafe-recovery (never a shell). One recovery job at a time.

Binds loopback only by default (BSAFE_RECOVERY_WEB_BIND). Any non-loopback bind
requires BSAFE_RECOVERY_WEB_SECRET; when that secret is set, every POST under
/api/* must send header X-BSAFE-Recovery-Token matching the secret (constant-time).

GET /api/* remains unauthenticated: use firewall or VPN if you expose the bind
address beyond trusted operators.
"""
from __future__ import annotations

import hashlib
import hmac
import ipaddress
import json
import os
import re
import shlex
import shutil
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlparse

def redact_argv_for_ui(av: list[str]) -> list[str]:
    out: list[str] = []
    i = 0
    sensitive_flags = {"--password", "--recovery-password"}
    while i < len(av):
        if av[i] in sensitive_flags and i + 1 < len(av):
            out.extend([av[i], "[redacted]"])
            i += 2
        else:
            out.append(av[i])
            i += 1
    return out


LISTEN = os.environ.get("BSAFE_RECOVERY_WEB_BIND", "127.0.0.1")
PORT = int(os.environ.get("BSAFE_RECOVERY_WEB_PORT", "8765"))
RECOVERY_WEB_SECRET = os.environ.get("BSAFE_RECOVERY_WEB_SECRET", "").strip()
BSAFE_BIN = os.environ.get("BSAFE_RECOVERY_BIN", "/usr/bin/bsafe-recovery")
STATIC_DIR = Path(__file__).resolve().parent / "static"
# Human-readable boot lines for boot-splash.html (written by bsafe-boot-milestones.service).
BOOT_LOG_PATH = Path("/run/bsafe-boot.log")
BOOT_STARTED_PATH = Path("/run/bsafe-boot.started")

# Writable output roots (realpath must start with one of these, or equal).
OUT_ROOTS = ("/tmp", "/home", "/mnt", "/media", "/var/tmp")

def _listen_binds_all_interfaces(host: str) -> bool:
    h = host.strip()
    # Empty hostname with ThreadingHTTPServer typically means all IPv4 interfaces.
    return h in ("", "0.0.0.0", "::")


def _listen_is_loopback_only(host: str) -> bool:
    return host.strip().lower() in ("127.0.0.1", "::1", "localhost")


def _listen_requires_recovery_secret(host: str) -> bool:
    """Broad network binds must provision a shared secret (checked at startup)."""
    if _listen_binds_all_interfaces(host):
        return True
    if not host.strip():
        return True
    return not _listen_is_loopback_only(host)


def _recovery_tokens_equal(secret: str, presented: str) -> bool:
    if not presented or not secret:
        return False
    a = secret.encode("utf-8")
    b = presented.encode("utf-8")
    if len(a) != len(b):
        return False
    return hmac.compare_digest(a, b)


_recovery_lock = threading.Lock()
# Volume snapshots use .bsm; whole-disk backups use .bdm (CLI accepts both via --manifest).
_manifest_re = re.compile(r"^[A-Za-z0-9._\-]+\.(?:bsm|bdm)$")
_at_re = re.compile(r"^[A-Za-z0-9._\-]+$")

# Container formats accepted by `bsafe-recovery restore --format`. Keep this
# list in sync with bsafe::image_writer::ParseFormat in the CLI.
_RESTORE_FORMATS = ("raw", "vhd", "vhd-dynamic", "vhdx", "vhdx-dynamic")

# Mountpoints we do not assign a Windows-style drive letter (noise on Ubuntu live).
_SKIP_DRIVE_PREFIXES = (
    "/proc",
    "/sys",
    "/dev",
    "/run/snapd",
    "/var/snap",
    "/snap",
    "/var/lib/snapd",
)


def _skip_mountpoint(mp: str) -> bool:
    if not mp or mp == "[SWAP]":
        return True
    for p in _SKIP_DRIVE_PREFIXES:
        if mp == p or mp.startswith(p + "/"):
            return True
    return False


def _collect_lsblk_mounts(nodes: list | None, out: set[str]) -> None:
    if not nodes:
        return
    for n in nodes:
        mps = n.get("mountpoints")
        if isinstance(mps, list):
            for m in mps:
                if m and not _skip_mountpoint(m):
                    out.add(m)
        mp = n.get("mountpoint")
        if mp and not _skip_mountpoint(mp):
            out.add(mp)
        _collect_lsblk_mounts(n.get("children"), out)


def augment_lsblk_windows_familiar(tree: dict | None) -> None:
    """
    Add win_* labels so the web UI can show Disk 0 / Partition 1 style rows (Disk Management-like).
    """
    bd = tree.get("blockdevices") if tree else None
    if not isinstance(bd, list):
        return

    disk_no = [0]

    def walk(nodes: list | None, part_ctx: dict[str, int] | None) -> None:
        if not nodes:
            return
        for n in nodes:
            t = (n.get("type") or "").lower()
            if t == "disk":
                d = disk_no[0]
                disk_no[0] += 1
                n["win_disk_number"] = d
                model = str(n.get("model") or "").strip() or "—"
                sz = str(n.get("size") or "")
                n["win_label_primary"] = f"Disk {d}"
                if model != "—" and sz:
                    n["win_label_secondary"] = f"{model} · {sz}"
                elif sz:
                    n["win_label_secondary"] = sz
                else:
                    n["win_label_secondary"] = model
                walk(n.get("children"), {"next": 1})
            elif t == "part" and part_ctx is not None:
                p = part_ctx["next"]
                part_ctx["next"] = p + 1
                n["win_partition_number"] = p
                n["win_label_primary"] = f"Partition {p}"
                n["win_label_secondary"] = str(n.get("name") or "")
                walk(n.get("children"), None)
            elif part_ctx is not None:
                # e.g. crypt / LVM directly under a disk: keep part_ctx for sibling partitions
                nm = str(n.get("name") or "")
                n["win_label_primary"] = nm or t.upper() or "Volume"
                n["win_label_secondary"] = (t or "").upper()
                walk(n.get("children"), part_ctx)
            else:
                nm = str(n.get("name") or "")
                n["win_label_primary"] = nm if nm else "—"
                n["win_label_secondary"] = (t or "volume").upper()
                walk(n.get("children"), None)

    walk(bd, None)


_drive_maps_cache: tuple[float, dict[str, str], dict[str, str]] | None = None
_DRIVE_MAP_TTL_SEC = 5.0


def host_drive_maps() -> tuple[dict[str, str], dict[str, str]]:
    """
    Build Windows-style drive letters for mounted volumes (Linux live → familiar letters).
    Returns (letter_without_colon -> mountpoint, mountpoint -> "C:" string with colon).
    """
    global _drive_maps_cache
    now = time.monotonic()
    if _drive_maps_cache is not None and (now - _drive_maps_cache[0]) < _DRIVE_MAP_TTL_SEC:
        return _drive_maps_cache[1], _drive_maps_cache[2]

    letter_to_mount: dict[str, str] = {}
    code, out, _err = run_system_argv(["lsblk", "-J", "-o", "MOUNTPOINTS"], 30)
    mounts: set[str] = set()
    if code == 0 and out.strip():
        try:
            data = json.loads(out)
            _collect_lsblk_mounts(data.get("blockdevices"), mounts)
        except json.JSONDecodeError:
            pass
    if "/" not in mounts:
        mounts.add("/")
    ordered = ["/"] if "/" in mounts else []
    ordered.extend(sorted(m for m in mounts if m != "/"))
    letter_to_mount["C"] = "/"
    n = ord("D")
    for m in ordered:
        if m == "/":
            continue
        if n > ord("Z"):
            break
        letter_to_mount[chr(n)] = m
        n += 1
    mount_to_letter = {v: f"{k}:" for k, v in letter_to_mount.items()}
    _drive_maps_cache = (now, letter_to_mount, mount_to_letter)
    return letter_to_mount, mount_to_letter


def _linux_path_from_drive_letter_path(user: str, letter_to_mount: dict[str, str]) -> str | None:
    """
    If user entered e.g. D:\\backup or E:/data, return Linux path. Else None.
    """
    s = user.strip()
    if len(s) < 2 or not s[0].isalpha() or s[1] != ":":
        return None
    letter = s[0].upper()
    if letter not in letter_to_mount:
        return None
    root = letter_to_mount[letter]
    tail = s[2:].replace("\\", "/").strip("/")
    if not tail:
        return root
    return os.path.normpath(os.path.join(root, *tail.split("/")))


def resolve_user_host_path(user: str) -> str:
    """Accept Linux paths or Windows-style D:\\path using current drive map."""
    s = (user or "").strip()
    if not s:
        return s
    ltom, _mtl = host_drive_maps()
    conv = _linux_path_from_drive_letter_path(s, ltom)
    if conv is not None:
        return conv
    return s


def normalize_snapshot_volume_path(p: str) -> str:
    """
    Catalog paths use backslashes from volume root. Users may type C:\\Windows\\… or /Windows/….
    Strip a leading drive letter; normalize to leading backslash. UNC: //host/share → \\\\host\\share.
    """
    s = (p or "").strip().replace("/", "\\")
    if not s:
        return "\\"
    if s.startswith("\\\\"):
        return s
    if s.startswith("//"):
        return "\\\\" + s[2:].replace("/", "\\")
    if len(s) >= 2 and s[0].isalpha() and s[1] == ":":
        s = s[2:].lstrip("\\")
        return "\\" + s if s else "\\"
    if not s.startswith("\\"):
        s = "\\" + s.lstrip("\\")
    return s


def _ipv4_netmask(prefixlen: object) -> str:
    try:
        n = int(prefixlen)
        if n < 0 or n > 32:
            return ""
        return str(ipaddress.IPv4Network(f"0.0.0.0/{n}").netmask)
    except (TypeError, ValueError):
        return ""


def parse_ip_json_gateways(out: str) -> dict[str, list[str]]:
    gateways: dict[str, list[str]] = {}
    try:
        data = json.loads(out)
    except json.JSONDecodeError:
        return gateways
    if not isinstance(data, list):
        return gateways
    for route in data:
        if not isinstance(route, dict):
            continue
        dst = str(route.get("dst") or "")
        gw = str(route.get("gateway") or "")
        dev = str(route.get("dev") or "")
        if dst != "default" or not gw or not dev:
            continue
        gateways.setdefault(dev, [])
        if gw not in gateways[dev]:
            gateways[dev].append(gw)
    return gateways


def parse_ip_json_interfaces(out: str, gateways: dict[str, list[str]] | None = None) -> list[dict]:
    rows: list[dict] = []
    gateways = gateways or {}
    try:
        data = json.loads(out)
    except json.JSONDecodeError:
        return rows
    if not isinstance(data, list):
        return rows
    for iface in data:
        if not isinstance(iface, dict):
            continue
        name = str(iface.get("ifname", "") or "")
        mac = str(iface.get("address", "") or "")
        for a in iface.get("addr_info") or []:
            if not isinstance(a, dict):
                continue
            fam = a.get("family")
            loc = a.get("local")
            if not loc:
                continue
            plen = a.get("prefixlen", "")
            rows.append(
                {
                    "interface": name,
                    "address": str(loc),
                    "prefixlen": plen,
                    "family": str(fam or ""),
                    "subnetMask": _ipv4_netmask(plen) if str(fam or "").lower() == "inet" else "",
                    "gateway": ", ".join(gateways.get(name, [])),
                    "mac": mac,
                }
            )
    return rows


def _real(p: str) -> str:
    try:
        return os.path.realpath(p)
    except OSError:
        return ""


def _validate_repo(repo: str) -> str:
    if not repo or not isinstance(repo, str):
        raise ValueError("repo is required")
    raw = resolve_user_host_path(repo.strip())
    r = _real(os.path.abspath(raw))
    if not r or not os.path.isdir(r):
        raise ValueError("repository path must be an existing directory")
    return r


def _validate_manifest_name(name: str) -> str:
    if not name or not isinstance(name, str):
        raise ValueError("manifest name is required")
    base = os.path.basename(name.strip())
    if base != name.strip() or not _manifest_re.match(base):
        raise ValueError("invalid manifest file name (use a .bsm or .bdm basename)")
    return base


def _validate_at(prefix: str) -> str:
    if not prefix or not isinstance(prefix, str):
        raise ValueError("at prefix is required")
    p = prefix.strip()
    if not _at_re.match(p):
        raise ValueError("invalid --at prefix")
    return p


def _validate_out(path: str, *, block_device: bool = False) -> str:
    if not path or not isinstance(path, str):
        raise ValueError("output path is required")
    raw = resolve_user_host_path(path.strip()) if not block_device else path.strip()
    if block_device:
        if ".." in raw or not raw.startswith("/dev/"):
            raise ValueError("invalid block device path")
        rp = _real(raw)
        if not rp.startswith("/dev/") or not os.path.exists(rp):
            raise ValueError("block device must exist under /dev")
        return rp
    # If the user typed a /dev/... path but did not tick the whole-disk + confirm
    # boxes, the validator would otherwise reject it with a generic "must be under
    # /tmp, /home, ..." message that does not hint at the real cause. Detect that
    # case explicitly so the UI can show a clear instruction.
    if raw.startswith("/dev/"):
        raise ValueError(
            "Refusing to write to block device " + raw.split()[0] +
            ": tick BOTH 'Target is a whole disk' AND 'I understand this erases the entire disk' "
            "to restore directly to a physical disk."
        )
    ap = os.path.abspath(raw)
    rp = _real(ap)
    if not rp:
        raise ValueError("invalid output path")
    parent = rp if os.path.isdir(rp) else _real(os.path.dirname(rp))
    ok = False
    for root in OUT_ROOTS:
        rr = _real(root)
        if parent == rr or parent.startswith(rr + os.sep):
            ok = True
            break
    if not ok:
        raise ValueError("output must be under /tmp, /home, /mnt, /media, or /var/tmp")
    return ap


def _validate_browse_path(p: str | None) -> str | None:
    if p is None or p == "":
        return None
    if not isinstance(p, str):
        raise ValueError("invalid path")
    # Windows-style or POSIX inside snapshot; allow backslashes and common chars.
    if len(p) > 4096 or "\x00" in p:
        raise ValueError("path too long or invalid")
    return p


_BSAFE_CLI_SECRET_MAX = 4096

# BSFRKE1 format v1 on-disk size (bsafe_recovery_linux repo_escrow_linux.cpp).
_BSFRKE1_V1_ESCROW_FILE_BYTES = 124


def _cli_secret_pair(flag: str, value: str) -> list[str]:
    if "\x00" in value or len(value) > _BSAFE_CLI_SECRET_MAX:
        raise ValueError(f"invalid value length for {flag}")
    return [flag, value]


def _validate_escrow_file_path(raw: str, *, label: str) -> str:
    if not raw or not isinstance(raw, str):
        raise ValueError(f"{label} must be a non-empty string")
    s = raw.strip()
    if len(s) > 4096 or "\x00" in s:
        raise ValueError(f"invalid {label}")
    ap = os.path.abspath(resolve_user_host_path(s))
    rp = _real(ap)
    if not rp or not os.path.isfile(rp):
        raise ValueError(f"{label} must be an existing file")
    try:
        sz = os.path.getsize(rp)
    except OSError as e:
        raise ValueError(f"{label} is not readable") from e
    if sz != _BSFRKE1_V1_ESCROW_FILE_BYTES:
        raise ValueError(
            f"{label} must be a BSFRKE1 v1 escrow file ({_BSFRKE1_V1_ESCROW_FILE_BYTES} bytes, got {sz})"
        )
    return rp


def _validate_escrow_binding_repo_path(raw: str | None) -> str | None:
    if raw is None or raw == "":
        return None
    if not isinstance(raw, str):
        raise ValueError("escrow_binding_repo_path must be a string")
    s = raw.strip()
    if not s:
        return None
    if len(s) > _BSAFE_CLI_SECRET_MAX or "\x00" in s or "\n" in s or "\r" in s:
        raise ValueError("invalid escrow_binding_repo_path")
    return s


def _crypto_unlock_argv(params: dict) -> list[str]:
    """Append --password and/or escrow unlock flags (parity with bsafe-recovery Linux CLI)."""
    out: list[str] = []
    esc_raw = params.get("recovery_escrow") or params.get("escrow_file")
    esc_path = ""
    if esc_raw not in (None, ""):
        if not isinstance(esc_raw, str):
            raise ValueError("recovery_escrow must be a string")
        esc_path = _validate_escrow_file_path(esc_raw.strip(), label="recovery_escrow")

    rp_raw = params.get("recovery_password")
    rp_s = ""
    if isinstance(rp_raw, str):
        rp_s = rp_raw.strip()
    elif rp_raw not in (None, ""):
        raise ValueError("recovery_password must be a string")
    if rp_s and not esc_path:
        raise ValueError("recovery_password requires recovery_escrow or escrow_file")

    bind = _validate_escrow_binding_repo_path(params.get("escrow_binding_repo_path"))
    if bind and not esc_path:
        raise ValueError("escrow_binding_repo_path requires recovery_escrow or escrow_file")

    if esc_path:
        out.extend(["--recovery-escrow", esc_path])
    if rp_s:
        out.extend(_cli_secret_pair("--recovery-password", rp_s))
    if bind:
        out.extend(["--escrow-binding-repo-path", bind])

    pw = params.get("password")
    if pw not in (None, ""):
        if not isinstance(pw, str):
            raise ValueError("invalid password field")
        ps = pw.strip()
        if ps:
            out.extend(_cli_secret_pair("--password", ps))

    return out


def _pick_manifest_args(params: dict) -> list[str]:
    if params.get("use_latest"):
        return ["--latest"]
    if params.get("at_prefix"):
        return ["--at", _validate_at(str(params["at_prefix"]))]
    if params.get("manifest"):
        return ["--manifest", _validate_manifest_name(str(params["manifest"]))]
    raise ValueError("provide manifest, at_prefix, or use_latest")


def _pick_restore_manifest_args(params: dict) -> list[str]:
    """restore accepts --disk-manifest (.bdm) XOR volume selection (WinPE parity)."""
    if params.get("disk_manifest"):
        return ["--disk-manifest", _validate_manifest_name(str(params["disk_manifest"]))]
    return _pick_manifest_args(params)


def build_argv(op: str, params: dict) -> list[str]:
    cmd = [BSAFE_BIN]
    if op == "version":
        return cmd + ["version"]
    if op == "help":
        return cmd + ["help"]
    if op == "list":
        repo = _validate_repo(params["repo"])
        # Match WinPE recovery UI: machine-readable ENTRY/DISK lines plus disk
        # manifests (same as `bsafe-recovery list --list-disks --telemetry`).
        out = cmd + ["list", "--repo", repo, "--list-disks", "--telemetry"]
        if params.get("volume"):
            v = str(params["volume"]).strip()
            if len(v) >= 2 and v[1] == ":":
                v = v[:2].upper()
            if len(v) != 2 or v[1] != ":" or not ("A" <= v[0] <= "Z"):
                raise ValueError("volume must be like C:")
            out += ["--volume", v]
        out += _crypto_unlock_argv(params)
        return out
    if op == "repo_preview":
        return cmd + ["repo-preview", "--repo", _validate_repo(params["repo"])]
    if op == "list_disk_volumes":
        repo = _validate_repo(params["repo"])
        dm = params.get("disk_manifest")
        if not dm:
            raise ValueError("disk_manifest is required")
        out = cmd + [
            "list-disk-volumes",
            "--repo",
            repo,
            "--disk-manifest",
            _validate_manifest_name(str(dm)),
        ]
        out += _crypto_unlock_argv(params)
        return out
    if op == "browse_list_dir":
        repo = _validate_repo(params["repo"])
        extra = _pick_manifest_args(params)
        argv = cmd + ["browse", "--repo", repo] + extra + ["--list-dir"]
        bp = _validate_browse_path(params.get("path"))
        if bp is not None:
            argv += ["--path", normalize_snapshot_volume_path(bp)]
        # Browse needs the password (and may need --best-effort) when the
        # backup is encrypted AND the .bscat catalog is missing: in that
        # case the CLI walks the volume image to rebuild the catalog,
        # which requires decryption. Always forward both, the CLI ignores
        # them when the catalog is already present.
        argv += _crypto_unlock_argv(params)
        if params.get("best_effort"):
            argv.append("--best-effort")
        return argv
    if op == "get":
        repo = _validate_repo(params["repo"])
        extra = _pick_manifest_args(params)
        path = params.get("path")
        if not path or not isinstance(path, str):
            raise ValueError("path is required for get")
        out = _validate_out(params["out"])
        argv = cmd + ["get", "--repo", repo] + extra + ["--path", normalize_snapshot_volume_path(path.strip()), "--out", out]
        argv += _crypto_unlock_argv(params)
        if params.get("best_effort"):
            argv.append("--best-effort")
        return argv
    if op == "verify":
        repo = _validate_repo(params["repo"])
        extra = _pick_manifest_args(params)
        argv = cmd + ["verify", "--repo", repo] + extra
        if params.get("quick"):
            argv.append("--quick")
        if params.get("check_seal"):
            argv.append("--check-seal")
        argv += _crypto_unlock_argv(params)
        return argv
    if op == "restore":
        repo = _validate_repo(params["repo"])
        extra = _pick_restore_manifest_args(params)
        erase = bool(params.get("erase_disk")) and bool(params.get("confirm_erase"))
        out = _validate_out(params["out"], block_device=erase)
        # Container format is opt-in; the CLI defaults to raw or to the
        # extension of --out when --format is omitted. Block devices must
        # always be raw because VHD/VHDX wrap the payload in headers/footers
        # that have no meaning for /dev/...; we surface a clear error here so
        # the UI can point at the format dropdown instead of letting the CLI
        # bail mid-write.
        if params.get("disk_manifest") and params.get("extra_free"):
            raise ValueError("--extra-free is not supported for whole-disk (.bdm) restore")
        fmt_raw = params.get("format")
        fmt = None
        if fmt_raw is not None:
            # Validate type before comparing to the empty string so that a
            # malformed client sending `format: []` or `format: 1` produces a
            # readable error rather than tripping the wrong branch.
            if not isinstance(fmt_raw, str):
                raise ValueError("format must be a string")
            fmt_norm = fmt_raw.strip().lower()
            if fmt_norm:
                if fmt_norm not in _RESTORE_FORMATS:
                    # Reflect a sanitized copy of the user input - the API is
                    # local-only, but the error bubbles into the UI which uses
                    # innerHTML in a few error paths.
                    safe = "".join(c for c in fmt_norm if c.isalnum() or c in "-_")
                    raise ValueError(
                        "invalid format '" + safe + "'; use one of: "
                        + ", ".join(_RESTORE_FORMATS)
                    )
                if erase and fmt_norm != "raw":
                    raise ValueError(
                        "Bare-metal restore must use --format raw (writing to a block "
                        "device); pick a regular file path for VHD/VHDX output."
                    )
                fmt = fmt_norm
        argv = cmd + ["restore", "--repo", repo] + extra + ["--out", out]
        if fmt:
            argv += ["--format", fmt]
        argv += _crypto_unlock_argv(params)
        if params.get("best_effort"):
            argv.append("--best-effort")
        if params.get("out_size"):
            argv += ["--out-size", str(params["out_size"]).strip()]
        if params.get("extra_free"):
            argv += ["--extra-free", str(params["extra_free"]).strip()]
        rw = params.get("restore_workers")
        if rw is not None and rw != "":
            try:
                argv += ["--restore-workers", str(int(rw))]
            except (TypeError, ValueError) as e:
                raise ValueError("invalid restore_workers") from e
        if params.get("restore_pack_order"):
            argv.append("--restore-pack-order")
        if erase:
            argv.append("--i-know-this-will-erase-the-disk")
        return argv
    raise ValueError("unknown op")


def run_system_argv(argv: list[str], timeout: int = 120) -> tuple[int, str, str]:
    try:
        p = subprocess.run(
            argv,
            capture_output=True,
            text=True,
            timeout=timeout,
            env={**os.environ, "LC_ALL": "C.UTF-8"},
        )
        return p.returncode, p.stdout or "", p.stderr or ""
    except subprocess.TimeoutExpired:
        return 124, "", f"command timed out after {timeout}s: {argv[0]}"
    except FileNotFoundError:
        return 127, "", f"command not found: {argv[0]}"
    except (OSError, PermissionError) as e:
        return 126, "", f"cannot execute {argv[0]}: {e}"


def _write_system_file(path: str, content: str, mode: int = 0o600) -> None:
    """Write content to a system path (server runs as root on the recovery image)."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(content)
    os.chmod(path, mode)


_wifi_op_lock = threading.Lock()
_WIFI_SSID_MAX = 200
_WIFI_PASS_MAX = 256
_ANSI_RE = re.compile(r"\x1b(?:\[[0-?]*[ -/]*[@-~]|\][^\x07]*(?:\x07|\x1b\\)|[@-Z\\-_])")
_C0_CONTROL_RE = re.compile(r"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]")

# Audit W8.2: one-click SMB share mount from the recovery web UI so
# Linux operators have parity with the WinPE "Connect to SMB share"
# affordance. Previously the button only printed copy/paste shell
# instructions, which is hostile in the middle of a recovery.
#
# Threat model:
# * The server runs as root (see bsafe-recovery-web.service) on this
#   single-purpose recovery image, so all system commands (mount, parted,
#   sfdisk, mkfs, systemctl, etc.) are called directly without sudo.
# * The HTTP server listens on loopback only by default (LISTEN /
#   BSAFE_RECOVERY_WEB_BIND). Non-loopback binds require BSAFE_RECOVERY_WEB_SECRET at
#   startup; POST /api/* also requires matching X-BSAFE-Recovery-Token whenever that
#   secret is set (see module docstring). Assume GET /api/* callers share that trust zone.
# * Credentials never appear on argv. We always write a temp
#   `credentials=` file at mode 0600 in /run/user/<uid> when present
#   (tmpfs, evicted on reboot) and pass it via -o credentials=.
_smb_op_lock = threading.Lock()
_SMB_HOST_RE = re.compile(r"^[A-Za-z0-9_.\-]{1,253}$")
# A single share name segment. cifs uses backslash for namespaces, so
# accept it but reject path separators.
_SMB_SEGMENT_RE = re.compile(r"^[A-Za-z0-9 _.\-$]{1,80}$")
_SMB_USER_MAX = 256
_SMB_PASS_MAX = 256


def _smb_split_share(raw: object) -> tuple[str, str]:
    """Parse `//server/share`, `\\\\server\\share`, or `smb://server/share`.

    Returns (server, share) or raises ValueError. We deliberately do
    NOT support deeper subpaths in the mount call; you can browse
    inside the mount once it is online.
    """
    if not isinstance(raw, str):
        raise ValueError("share must be a string like //server/share")
    s = raw.strip()
    if not s:
        raise ValueError("share is empty")
    if s.lower().startswith("smb://"):
        s = s[6:]
    s = s.replace("\\", "/")
    while s.startswith("/"):
        s = s[1:]
    parts = [p for p in s.split("/") if p != ""]
    if len(parts) < 2:
        raise ValueError("share must look like //server/share or \\\\server\\share")
    server, share = parts[0], parts[1]
    if not _SMB_HOST_RE.match(server):
        raise ValueError("invalid SMB server name (letters, digits, dot, dash, underscore)")
    if not _SMB_SEGMENT_RE.match(share):
        raise ValueError("invalid SMB share name")
    return server, share


def _smb_normalize_user(server: str, user: str | None) -> tuple[str | None, str | None]:
    """Normalize Windows-style SMB users for mount.cifs credentials files."""
    if user is None:
        return None, None
    u = user.replace("/", "\\")
    if "\\" not in u:
        return u, None
    domain, name = u.split("\\", 1)
    domain = domain.strip()
    name = name.strip()
    if not domain or not name:
        raise ValueError("username must look like user, DOMAIN\\user, or .\\user")
    if domain == ".":
        domain = server
    if len(domain) > _SMB_USER_MAX:
        raise ValueError("domain too long")
    if "\x00" in domain or "\n" in domain or "\r" in domain:
        raise ValueError("invalid domain")
    return name, domain


def _smb_validate_optional(s: object | None, max_len: int, label: str) -> str | None:
    if s is None:
        return None
    if not isinstance(s, str):
        raise ValueError(f"{label} must be a string")
    t = s.strip()
    if t == "":
        return None
    if len(t) > max_len:
        raise ValueError(f"{label} too long")
    if "\x00" in t or "\n" in t or "\r" in t:
        raise ValueError(f"invalid {label}")
    return t


def _smb_mount_root() -> str:
    return "/mnt/smb"


_usb_mount_lock = threading.Lock()
_USB_MOUNT_ROOT = "/media/bsafe"
_USB_FSTYPES_RW_USER = {"vfat", "fat", "fat16", "fat32", "exfat", "ntfs", "ntfs3", "fuseblk"}
_USB_FSTYPES_SAFE = _USB_FSTYPES_RW_USER | {
    "ext2", "ext3", "ext4", "xfs", "btrfs", "iso9660", "udf"
}
_BACKUP_FILE_EXTS = {".bst", ".bse", ".bsm", ".bdm"}


def _safe_mount_name(*parts: object) -> str:
    raw = "_".join(str(p or "").strip() for p in parts if str(p or "").strip())
    raw = re.sub(r"[^A-Za-z0-9._-]+", "_", raw).strip("._-")
    return raw[:80] or "usb"


def _mountpoint_list(n: dict) -> list[str]:
    out: list[str] = []
    mps = n.get("mountpoints")
    if isinstance(mps, list):
        out.extend(str(m) for m in mps if m and str(m) != "[SWAP]")
    mp = n.get("mountpoint")
    if mp and str(mp) != "[SWAP]":
        out.append(str(mp))
    seen: set[str] = set()
    uniq: list[str] = []
    for m in out:
        if m not in seen:
            seen.add(m)
            uniq.append(m)
    return uniq


def _lsblk_removable_nodes() -> list[dict]:
    cols = "NAME,PATH,KNAME,FSTYPE,LABEL,UUID,MOUNTPOINTS,TYPE,RM,HOTPLUG,RO,SIZE,MODEL,TRAN"
    code, out, _err = run_system_argv(["lsblk", "-J", "-p", "-o", cols], 30)
    if code != 0 or not out.strip():
        return []
    try:
        data = json.loads(out)
    except json.JSONDecodeError:
        return []
    nodes: list[dict] = []

    def walk(items: list | None, removable_parent: bool) -> None:
        if not items:
            return
        for n in items:
            if not isinstance(n, dict):
                continue
            rm = str(n.get("rm") or "").lower() in {"1", "true"}
            hp = str(n.get("hotplug") or "").lower() in {"1", "true"}
            tran = str(n.get("tran") or "").lower()
            removable = removable_parent or rm or hp or tran == "usb"
            if removable:
                nodes.append(n)
            walk(n.get("children"), removable)

    walk(data.get("blockdevices"), False)
    return nodes


def automount_usb_volumes() -> dict:
    """Mount removable USB-ish filesystems so the kiosk can browse backup media.

    We only consider removable/hotplug/USB lsblk nodes with known local filesystems
    and mount them under /media/bsafe. Existing mounts are left alone.
    """
    global _drive_maps_cache
    mounted: list[dict] = []
    failed: list[dict] = []
    seen_mounts: set[str] = set()
    uid = os.getuid()
    gid = os.getgid()
    with _usb_mount_lock:
        os.makedirs(_USB_MOUNT_ROOT, mode=0o755, exist_ok=True)
        for n in _lsblk_removable_nodes():
            fstype = str(n.get("fstype") or "").lower()
            typ = str(n.get("type") or "").lower()
            dev = str(n.get("path") or n.get("name") or "")
            if typ not in {"part", "disk"} or not dev.startswith("/dev/") or not fstype:
                continue
            if fstype not in _USB_FSTYPES_SAFE:
                continue
            mps = _mountpoint_list(n)
            if mps:
                for mp in mps:
                    seen_mounts.add(mp)
                    mounted.append({"device": dev, "mountpoint": mp, "fstype": fstype, "already": True})
                continue
            label = n.get("label") or n.get("uuid") or os.path.basename(dev)
            mp = os.path.join(_USB_MOUNT_ROOT, _safe_mount_name(label, os.path.basename(dev)))
            os.makedirs(mp, mode=0o755, exist_ok=True)
            opts = ["rw", "nosuid", "nodev", "noexec"]
            if str(n.get("ro") or "").lower() in {"1", "true"}:
                opts[0] = "ro"
            if fstype in {"iso9660", "udf"}:
                opts[0] = "ro"
            if fstype in _USB_FSTYPES_RW_USER:
                opts.extend([f"uid={uid}", f"gid={gid}", "umask=022", "iocharset=utf8"])
            mount_type = "vfat" if fstype in {"fat", "fat16", "fat32"} else fstype
            argv = ["mount", "-t", mount_type, "-o", ",".join(opts), dev, mp]
            code, out, err = run_system_argv(argv, 30)
            if code != 0 and opts[0] == "rw":
                ro_opts = ["ro"] + opts[1:]
                code, out, err = run_system_argv(["mount", "-t", mount_type, "-o", ",".join(ro_opts), dev, mp], 30)
            if code == 0:
                seen_mounts.add(mp)
                mounted.append({"device": dev, "mountpoint": mp, "fstype": fstype, "already": False})
            else:
                try:
                    os.rmdir(mp)
                except OSError:
                    pass
                failed.append({
                    "device": dev,
                    "fstype": fstype,
                    "error": (err or out or f"mount failed ({code})").strip().splitlines()[-1],
                })
        _drive_maps_cache = None
    return {"ok": True, "mounted": mounted, "failed": failed}


def _findmnt_source_for_path(path: str) -> str | None:
    """Return the kernel device hosting *path* (e.g. ``/dev/sdb2``), or None."""
    if not path:
        return None
    code, out, _err = run_system_argv(["findmnt", "-n", "-o", "SOURCE", "--target", path], 15)
    if code != 0:
        return None
    line = (out or "").strip().splitlines()
    if not line:
        return None
    src = line[0].strip()
    if "[" in src and "]" in src:
        # e.g. "none[/dev/loop0]" from some stacked layouts; trim to bracketed dev if present
        if "/dev/" in src:
            inner = src.split("[", 1)[1].split("]", 1)[0]
            if inner.startswith("/dev/"):
                src = inner
    if not src.startswith("/dev/"):
        return None
    try:
        return os.path.realpath(src)
    except OSError:
        return src


def _base_block_device(dev: str | None) -> str | None:
    """Return the parent disk device for a partition (``/dev/sdb1`` -> ``/dev/sdb``)."""
    if not dev or not dev.startswith("/dev/"):
        return None
    try:
        rp = os.path.realpath(dev)
    except OSError:
        rp = dev
    code, out, _err = run_system_argv(["lsblk", "-dn", "-o", "PKNAME", rp], 15)
    pk = (out or "").strip().split()[0] if (out or "").strip() else ""
    if not pk:
        return rp
    if pk.startswith("/dev/"):
        base = pk
    else:
        base = "/dev/" + pk
    try:
        return os.path.realpath(base)
    except OSError:
        return base


def _live_boot_base_disk() -> str | None:
    """Disk used for the live boot medium (e.g. the USB you booted from), if detectable."""
    for p in ("/lib/live/mount/medium", "/run/live/medium"):
        try:
            if os.path.isdir(p):
                src = _findmnt_source_for_path(p)
                if src:
                    return _base_block_device(src)
        except OSError:
            continue
    return None


def _live_medium_partition_dev() -> str | None:
    """Block device hosting ``/lib/live/mount/medium`` (the boot partition), if any."""
    for p in ("/lib/live/mount/medium", "/run/live/medium"):
        try:
            if os.path.isdir(p):
                src = _findmnt_source_for_path(p)
                if src:
                    return src
        except OSError:
            continue
    return None


def _screenshot_mount_rank(real_mp: str, boot_disk: str | None, live_part: str | None) -> tuple[int, str]:
    """Lower tuple sorts first: boot USB data partition, then boot USB live partition, then other drives."""
    src = _findmnt_source_for_path(real_mp)
    mdisk = _base_block_device(src) if src else None
    if not boot_disk or not mdisk or mdisk != boot_disk:
        return (2, real_mp)
    if (
        live_part
        and src
        and os.path.realpath(src) == os.path.realpath(live_part)
    ):
        return (1, real_mp)
    return (0, real_mp)


def _flush_capture_path(out_path: str) -> dict:
    """Flush page cache to disk for *out_path* (USB-safe removal). Best-effort."""
    notes: list[str] = []
    try:
        fd = os.open(out_path, os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
    except OSError as e:
        notes.append(f"fsync file: {e}")
    parent = os.path.dirname(out_path)
    try:
        dfd = os.open(parent, os.O_DIRECTORY | os.O_RDONLY)
        try:
            os.fsync(dfd)
        finally:
            os.close(dfd)
    except OSError as e:
        notes.append(f"fsync directory: {e}")
    if shutil.which("sync"):
        code, _out, err = run_system_argv(["sync", "-f", out_path], 180)
        if code != 0:
            tail = (err or "").strip().splitlines()
            notes.append((tail[-1] if tail else f"sync -f failed ({code})")[:400])
    else:
        try:
            os.sync()
        except (AttributeError, OSError) as e:
            notes.append(f"sync fallback: {e}")
    dev = _findmnt_source_for_path(out_path)
    if dev and shutil.which("blockdev"):
        fs = ""
        code_fs, fs_out, _fse = run_system_argv(
            ["findmnt", "-n", "-o", "FSTYPE", "--target", out_path],
            15,
        )
        if code_fs == 0 and (fs_out or "").strip():
            fs = (fs_out or "").strip().splitlines()[0].lower()
        # ntfs-3g and similar FUSE stacks often reject blockdev flush; sync -f already ran.
        if fs not in ("fuseblk", "fuse"):
            code, _out, err = run_system_argv(["blockdev", "--flushbufs", dev], 60)
            if code != 0:
                tail = (err or "").strip().splitlines()
                notes.append((tail[-1] if tail else f"blockdev flush ({dev}) failed ({code})")[:400])
    return {"flush_ok": len(notes) == 0, "flush_notes": notes}


def _clean_release_usb_volume(volume_mount: str) -> dict:
    """Unmount the volume we used, then run automount again.

    For FAT/exFAT (and similar) the kernel normally clears the "dirty" volume state only on a
    **clean** umount. Syncing file data alone can still leave Windows asking to "scan and fix"
    after a hard pull. Operators expect the recovery UI to leave sticks Windows-friendly.
    """
    notes: list[str] = []
    try:
        mp = os.path.realpath(volume_mount)
    except OSError:
        return {"release_ok": False, "release_notes": ["invalid mountpoint"]}
    root = os.path.realpath(_USB_MOUNT_ROOT)
    if not (mp == root or mp.startswith(root + os.sep)):
        return {"release_ok": True, "release_notes": []}
    if not os.path.ismount(mp):
        return {"release_ok": True, "release_notes": []}
    code, out, err = run_system_argv(["umount", mp], 45)
    if code != 0:
        tail = (err or out or "").strip().splitlines()
        notes.append((tail[-1] if tail else f"umount failed ({code})")[:400])
        return {"release_ok": False, "release_notes": notes}
    automount_usb_volumes()
    return {"release_ok": True, "release_notes": []}


def _realpath_under_usb_bsafe_mounts(p: str) -> str | None:
    """If *p* resolves to a path at or under /media/bsafe, return that realpath; else None."""
    if not p or not isinstance(p, str):
        return None
    try:
        rp = os.path.realpath(os.path.abspath(p.strip()))
    except OSError:
        return None
    root = os.path.realpath(_USB_MOUNT_ROOT)
    if rp == root or rp.startswith(root + os.sep):
        return rp
    return None


def _usb_volume_mountpoints_for_screenshots() -> list[str]:
    """Return writable USB mounts under /media/bsafe; boot USB (same disk as live medium) first."""
    root = os.path.realpath(_USB_MOUNT_ROOT)
    boot_disk = _live_boot_base_disk()
    live_part = _live_medium_partition_dev()
    ranked: list[tuple[tuple[int, str], str]] = []
    if not os.path.isdir(root):
        return []
    try:
        names = os.listdir(root)
    except OSError:
        return []
    for name in names:
        mp = os.path.join(root, name)
        try:
            if not os.path.isdir(mp) or not os.path.ismount(mp) or not os.access(mp, os.W_OK):
                continue
            real_mp = os.path.realpath(mp)
            key = _screenshot_mount_rank(real_mp, boot_disk, live_part)
            ranked.append((key, real_mp))
        except OSError:
            continue
    ranked.sort(key=lambda t: t[0])
    return [p for _k, p in ranked]


def _pick_usb_screenshot_base_mount(requested: str | None) -> tuple[str | None, str | None]:
    """Resolve which USB mount receives screenshots. Returns (mountpoint, error_or_none)."""
    automount_usb_volumes()
    if isinstance(requested, str) and requested.strip():
        cand = _realpath_under_usb_bsafe_mounts(requested.strip())
        if not cand:
            return None, "USB path must be under /media/bsafe (use a mounted backup USB volume)."
        if not os.path.isdir(cand) or not os.path.ismount(cand):
            return None, "That path is not a mounted USB volume. Connect the drive and wait a moment."
        if not os.access(cand, os.W_OK):
            return None, "That USB volume looks read-only. Unlock write protection or use another drive."
        return cand, None
    mps = _usb_volume_mountpoints_for_screenshots()
    if not mps:
        return (
            None,
            "No writable USB volume found under /media/bsafe. Plug in a USB stick "
            "(FAT/exFAT/NTFS) and use Recover → refresh drives, then try again.",
        )
    return mps[0], None


_SUPPORT_SECTION_MAX = 14_000
_SUPPORT_FILE_MAX = 600_000


def _diag_section(title: str, argv: list[str], timeout: int = 25) -> str:
    """Run one diagnostic command and return a titled text block."""
    header = f"=== {title} ===\n"
    if not argv:
        return header + "(no command)\n\n"
    if argv[0] != "/bin/sh" and shutil.which(argv[0]) is None:
        return header + f"(command not found: {argv[0]})\n\n"
    code, out, err = run_system_argv(argv, timeout)
    blob = ((out or "") + ("\n" if (out or "").strip() and (err or "").strip() else "") + (err or "")).strip()
    if not blob:
        blob = f"(exit {code}, no output)"
    if len(blob) > _SUPPORT_SECTION_MAX:
        blob = blob[:_SUPPORT_SECTION_MAX] + "\n... [section truncated]\n"
    return f"{header}$ {' '.join(argv)}\n{blob}\n\n"


def _read_file_section(title: str, path: str, max_bytes: int = 32_000) -> str:
    header = f"=== {title} ===\n"
    try:
        with open(path, "rb") as f:
            raw = f.read(max_bytes)
        text = raw.decode("utf-8", errors="replace")
        if len(raw) >= max_bytes:
            text += "\n... [file truncated]\n"
        return header + text.rstrip() + "\n\n"
    except OSError as e:
        return header + f"(unreadable: {e})\n\n"


def _wifi_dns_triage_cmd_blocks() -> list[tuple[str, list[str], int]]:
    """Commands bundled with every screenshot (same checklist as tty1 Wi-Fi triage)."""
    return [
        ("bsafe-diag", ["/bin/sh", "-c", "bsafe-diag 2>&1"], 95),
        (
            "systemctl is-active iwd bsafe-wifi-ready bsafe-iwd-bootstrap",
            [
                "systemctl",
                "is-active",
                "iwd",
                "bsafe-wifi-ready",
                "bsafe-iwd-bootstrap",
            ],
            12,
        ),
        (
            "systemctl is-active systemd-resolved ufw nftables",
            ["systemctl", "is-active", "systemd-resolved", "ufw", "nftables"],
            12,
        ),
        ("cat /etc/resolv.conf", ["/bin/sh", "-c", "ls -la /etc/resolv.conf 2>&1; cat /etc/resolv.conf 2>&1"], 10),
        (
            "journalctl -u iwd -b (tail -20)",
            ["/bin/sh", "-c", "journalctl -u iwd -b --no-pager 2>&1 | tail -20"],
            20,
        ),
        (
            "resolvconf runtime",
            [
                "/bin/sh",
                "-c",
                "ls -la /run/resolvconf 2>&1; "
                "for f in /run/resolvconf/resolv.conf /run/resolvconf/interface/*; do "
                '[ -f "$f" ] || continue; echo "--- $f ---"; cat "$f" 2>/dev/null; done',
            ],
            15,
        ),
        (
            "firewall rules (expect empty on recovery live)",
            [
                "/bin/sh",
                "-c",
                "if command -v nft >/dev/null 2>&1; then nft list ruleset 2>&1 | head -40; "
                "elif command -v iptables >/dev/null 2>&1; then iptables -L -n 2>&1 | head -40; "
                'else echo "(no nft/iptables)"; fi',
            ],
            15,
        ),
    ]


def _collect_support_diagnostics_text() -> str:
    """Text bundle for support: boot, storage, Wi-Fi, network, GUI, and service logs."""
    parts: list[str] = [
        "=== BSAFE recovery support bundle ===\n",
        f"generated_utc: {time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}\n",
        f"generated_local: {time.strftime('%Y-%m-%d %H:%M:%S', time.localtime())}\n\n",
        "=== Wi-Fi / DNS triage (saved with screenshot) ===\n",
        "Mirrors tty1: bsafe-diag; systemctl is-active iwd …; resolv.conf; journalctl iwd\n\n",
    ]
    for title, argv, timeout in _wifi_dns_triage_cmd_blocks():
        parts.append(_diag_section(title, argv, timeout))
    for diag_bin in ("/usr/bin/bsafe-diag", "/usr/local/sbin/bsafe-diag"):
        if os.path.isfile(diag_bin) and os.access(diag_bin, os.X_OK):
            run_system_argv([diag_bin], 90)
            if os.path.isfile("/tmp/bsafe-diag.txt"):
                parts.append(_read_file_section("bsafe-diag (/tmp/bsafe-diag.txt)", "/tmp/bsafe-diag.txt", 48_000))
            break
    if os.path.isfile("/usr/local/sbin/bsafe-wifi-status") and os.access("/usr/local/sbin/bsafe-wifi-status", os.X_OK):
        parts.append(_diag_section("bsafe-wifi-status", ["/usr/local/sbin/bsafe-wifi-status"], 35))
    for path, label in (
        ("/run/bsafe-deferred-storage.log", "deferred storage log"),
        ("/run/bsafe-touchpad-enable.log", "touchpad enable log"),
        ("/run/bsafe-logind-powerkey.log", "logind powerkey log"),
        ("/run/bsafe-boot.log", "boot milestones log"),
        ("/run/bsafe-wifi-driver-probe.log", "wifi driver probe log"),
    ):
        if os.path.isfile(path):
            parts.append(_read_file_section(label, path, 24_000))
    cmd_blocks: list[tuple[str, list[str], int]] = [
        ("uname", ["uname", "-a"], 8),
        ("cmdline", ["/bin/sh", "-c", "cat /proc/cmdline 2>/dev/null"], 8),
        ("bsafe-recovery version", ["bsafe-recovery", "version"], 12),
        ("api health", ["curl", "-sS", "--max-time", "4", "http://127.0.0.1:8765/api/health"], 10),
        (
            "systemctl is-active (bsafe + iwd)",
            [
                "systemctl",
                "is-active",
                "bsafe-usb-automount-ready",
                "bsafe-wifi-ready",
                "bsafe-iwd-bootstrap",
                "bsafe-deferred-storage",
                "bsafe-recovery-web",
                "lightdm",
                "iwd",
                "dbus",
            ],
            15,
        ),
        (
            "systemctl is-enabled (network stack)",
            [
                "systemctl",
                "is-enabled",
                "iwd",
                "systemd-networkd",
                "NetworkManager",
                "connman",
                "networking",
            ],
            15,
        ),
        ("systemctl status iwd", ["systemctl", "status", "iwd", "--no-pager", "-l"], 20),
        ("systemctl status bsafe-iwd-bootstrap", ["systemctl", "status", "bsafe-iwd-bootstrap", "--no-pager", "-l"], 15),
        ("journalctl iwd (boot)", ["journalctl", "-u", "iwd", "-b", "--no-pager", "-n", "50", "-o", "short-precise"], 25),
        (
            "journalctl bsafe-iwd-bootstrap",
            ["journalctl", "-u", "bsafe-iwd-bootstrap", "-b", "--no-pager", "-n", "30", "-o", "short-precise"],
            20,
        ),
        (
            "journalctl bsafe-recovery-web",
            ["journalctl", "-u", "bsafe-recovery-web", "-b", "--no-pager", "-n", "25", "-o", "short-precise"],
            20,
        ),
        ("journalctl lightdm", ["journalctl", "-u", "lightdm", "-b", "--no-pager", "-n", "20", "-o", "short-precise"], 20),
        ("rfkill", ["rfkill", "list"], 10),
        ("lspci network", ["/bin/sh", "-c", "lspci -nn 2>/dev/null | grep -iE 'network|wireless|wifi|wlan' || lspci -nn 2>/dev/null | tail -20"], 15),
        ("lsmod wifi", ["/bin/sh", "-c", "lsmod 2>/dev/null | grep -iE 'iwl|wifi|wlan|cfg80211|mac80211|rtw|mt7|brcm|ath' || echo '(no wifi modules loaded)'"], 12),
        (
            "wifi firmware (RTL8852CE)",
            ["/bin/sh", "-c", "ls -la /lib/firmware/rtw89/rtw8852c_fw*.bin 2>&1 || echo '(no rtw8852c firmware)'"],
            10,
        ),
        ("ip link", ["ip", "-br", "link"], 12),
        ("ip addr", ["ip", "-br", "addr"], 12),
        ("ip route", ["ip", "route"], 12),
        ("iw dev", ["iw", "dev"], 15),
        ("iwctl device list", ["iwctl", "device", "list"], 20),
        ("iwctl station list", ["iwctl", "station", "list"], 20),
        ("lsblk", ["lsblk", "-o", "NAME,TYPE,SIZE,MODEL,TRAN,MOUNTPOINTS,FSTYPE"], 25),
        ("mount", ["/bin/sh", "-c", "mount | sort"], 15),
        ("df", ["df", "-hT"], 15),
        (
            "dmesg (storage wifi input udev)",
            [
                "/bin/sh",
                "-c",
                "dmesg 2>/dev/null | grep -iE 'iwd|iwl|wifi|wlan|rfkill|firmware|vmd|nvme|ata|scsi|udev|i2c|hid|input|clocksource|error|fail' | tail -80",
            ],
            20,
        ),
        ("dmesg tail", ["/bin/sh", "-c", "dmesg 2>/dev/null | tail -40"], 15),
        ("loginctl inhibitors", ["loginctl", "list-inhibitors"], 12),
    ]
    for title, argv, timeout in cmd_blocks:
        parts.append(_diag_section(title, argv, timeout))
    for cfg in ("/etc/iwd/main.conf", "/etc/resolv.conf"):
        if os.path.isfile(cfg):
            parts.append(_read_file_section(cfg, cfg, 8_000))
    parts.append(_diag_section("ls /var/lib/iwd", ["/bin/sh", "-c", "ls -la /var/lib/iwd /run/iwd 2>&1"], 10))
    parts.append("=== recovery-web Wi-Fi snapshot (read-only; does not restart iwd) ===\n")
    try:
        parts.append(f"iwd_active: {_wifi_iwd_active()}\n")
        iface, hint = _wifi_station_iface()
        parts.append(f"station_iface: {iface}\n")
        if hint:
            parts.append(f"station_hint: {hint}\n")
        if iface and _wifi_iwd_active():
            _c, _o, _e = run_system_argv(["iwctl", "station", iface, "get-networks"], 15)
            if (_o or "").strip():
                parts.append(f"get-networks:\n{(_o or '')[:4000]}\n")
        jhint = _wifi_iwd_journal_hint()
        if jhint:
            parts.append(f"iwd_journal_last: {jhint}\n")
    except Exception as e:
        parts.append(f"probe_error: {type(e).__name__}: {e}\n")
    parts.append("\n")
    text = "".join(parts)
    if len(text) > _SUPPORT_FILE_MAX:
        text = text[:_SUPPORT_FILE_MAX] + "\n=== END (bundle truncated) ===\n"
    return text


def _write_support_bundle(screens_dir: str, stem: str) -> dict:
    """Write ``{stem}-support.txt`` next to the screenshot PNG."""
    path = os.path.join(screens_dir, f"{stem}-support.txt")
    try:
        text = _collect_support_diagnostics_text()
        with open(path, "w", encoding="utf-8", errors="replace") as f:
            f.write(text)
        sz = os.path.getsize(path)
        return {"ok": True, "path": path, "bytes": sz, "error": ""}
    except OSError as e:
        return {"ok": False, "path": None, "bytes": 0, "error": str(e)}


def _capture_root_display_png(out_path: str) -> tuple[bool, str]:
    """Capture the full X11 screen to a PNG using the first available tool."""
    env = {**os.environ, "LC_ALL": "C.UTF-8"}
    env.setdefault("DISPLAY", ":0")
    # LightDM session cookie lives in the autologin (user) account; the web server runs as root.
    _xauth = "/home/user/.Xauthority"
    if os.path.isfile(_xauth):
        env["XAUTHORITY"] = _xauth
    last_err = ""
    candidates: list[list[str]] = [
        ["scrot", "-z", out_path],
        ["import", "-silent", "-window", "root", out_path],
    ]
    for argv in candidates:
        bin0 = argv[0]
        if not shutil.which(bin0):
            continue
        try:
            p = subprocess.run(
                argv,
                capture_output=True,
                text=True,
                timeout=25,
                env=env,
                check=False,
            )
        except (subprocess.TimeoutExpired, OSError) as e:
            last_err = f"{bin0}: {type(e).__name__}: {e}"
            continue
        tail = (p.stderr or p.stdout or "").strip()
        if p.returncode != 0:
            last_err = f"{bin0} exited {p.returncode}" + (f": {tail.splitlines()[-1]}" if tail else "")
            continue
        try:
            if os.path.isfile(out_path) and os.path.getsize(out_path) > 0:
                return True, ""
        except OSError:
            pass
        last_err = f"{bin0} reported success but {out_path} is missing or empty"
    if not last_err:
        last_err = "No screenshot tool found (install scrot or imagemagick on the recovery image)."
    return False, last_err


_CAPTURE_CONF_PATH = "/etc/bsafe-recovery-capture.conf"


def _capture_include_support_bundle(body: dict) -> bool:
    """Whether to write ``-support.txt`` next to the PNG (off on customer ISO builds)."""
    if body.get("include_support") is False:
        return False
    if body.get("include_support") is True:
        return True
    if os.path.isfile(_CAPTURE_CONF_PATH):
        try:
            with open(_CAPTURE_CONF_PATH, encoding="utf-8", errors="replace") as f:
                for raw in f:
                    line = raw.strip()
                    if not line or line.startswith("#"):
                        continue
                    if line.startswith("include_support_bundle="):
                        val = line.split("=", 1)[1].strip().lower()
                        return val not in ("0", "false", "no", "off")
        except OSError:
            pass
    return True


def save_screenshot_to_usb(body: dict) -> dict:
    """Create ``screens/`` on a USB volume under /media/bsafe and save a full-screen PNG.

    When enabled (internal builds), also writes ``{same-stem}-support.txt`` diagnostics.

    Picks volumes under /media/bsafe, **preferring the same USB stick you booted from**
    (when the live medium is visible under ``/lib/live/mount/medium``) and **other
    writable partitions on that disk** ahead of the read-only live partition.

    Optional JSON: ``mountpoint`` (path to a specific volume under /media/bsafe),
    ``include_support`` (bool, overrides ``/etc/bsafe-recovery-capture.conf``),
    ``skip_clean_remount``: if true, do not umount/remount (debug only).

    After the file is written, runs **fsync**, ``sync -f``, and ``blockdev --flushbufs``
    (when not FUSE) so data reaches the device. Then **umount** that ``/media/bsafe/...``
    volume and **automount** again so FAT/exFAT mark a clean shutdown, which reduces
    "scan and fix this drive" prompts on Windows after unplugging.
    """
    requested = body.get("mountpoint")
    mount, err = _pick_usb_screenshot_base_mount(requested if isinstance(requested, str) else None)
    if not mount:
        return {"ok": False, "error": err or "could not pick a USB mount"}
    screens_dir = os.path.join(mount, "screens")
    try:
        os.makedirs(screens_dir, mode=0o755, exist_ok=True)
        if not os.path.isdir(screens_dir) or not os.access(screens_dir, os.W_OK):
            return {"ok": False, "error": "Cannot write to the screens folder on the USB volume."}
    except OSError as e:
        return {"ok": False, "error": f"Cannot create screens folder: {e}"}
    stamp = time.strftime("%Y%m%d-%H%M%S", time.localtime())
    stem = f"bsafe-scrn-{stamp}"
    base = stem + ".png"
    out_path = os.path.join(screens_dir, base)
    ok, cap_err = _capture_root_display_png(out_path)
    if not ok:
        return {"ok": False, "error": cap_err or "screenshot failed", "mountpoint": mount, "screens_dir": screens_dir}
    try:
        sz = os.path.getsize(out_path)
    except OSError:
        sz = 0
    support: dict = {"ok": False}
    if _capture_include_support_bundle(body):
        support = _write_support_bundle(screens_dir, stem)
    flush = _flush_capture_path(out_path)
    if support.get("ok") and support.get("path"):
        sup_flush = _flush_capture_path(support["path"])
        if not sup_flush.get("flush_ok"):
            flush["flush_ok"] = False
            flush.setdefault("flush_notes", []).extend(sup_flush.get("flush_notes") or [])
    release = {"release_ok": True, "release_notes": []}
    if body.get("skip_clean_remount") is not True:
        release = _clean_release_usb_volume(mount)
    out: dict = {
        "ok": True,
        "path": out_path,
        "mountpoint": mount,
        "screens_dir": screens_dir,
        "bytes": sz,
        "flushed": bool(flush.get("flush_ok")),
        "flush_notes": flush.get("flush_notes") or [],
        "released_clean": bool(release.get("release_ok")),
        "release_notes": release.get("release_notes") or [],
    }
    if support.get("ok") and support.get("path"):
        out["support_path"] = support["path"]
        out["support_bytes"] = support.get("bytes") or 0
    elif support.get("error"):
        out["support_error"] = support["error"]
    return out


def _backup_repo_path_for_file(path: str) -> str:
    p = Path(path)
    if p.suffix.lower() in {".bsm", ".bdm"} and p.parent.name.lower() == "manifests":
        return str(p.parent.parent)
    return str(p.parent)


def scan_backup_locations() -> dict:
    mount_result = automount_usb_volumes()
    roots: list[str] = []
    for item in mount_result.get("mounted", []):
        mp = item.get("mountpoint")
        if isinstance(mp, str) and os.path.isdir(mp) and mp not in roots:
            roots.append(mp)
    backups: list[dict] = []
    max_dirs = 2500
    max_depth = 7
    for root in roots:
        root_depth = root.rstrip(os.sep).count(os.sep)
        visited = 0
        for dirpath, dirnames, filenames in os.walk(root):
            visited += 1
            if visited > max_dirs:
                dirnames[:] = []
                break
            depth = dirpath.rstrip(os.sep).count(os.sep) - root_depth
            if depth >= max_depth:
                dirnames[:] = []
            dirnames[:] = [d for d in dirnames if not d.startswith(".") and d not in {"$RECYCLE.BIN", "System Volume Information"}]
            for fn in filenames:
                ext = os.path.splitext(fn)[1].lower()
                if ext not in _BACKUP_FILE_EXTS:
                    continue
                full = os.path.join(dirpath, fn)
                backups.append({
                    "file": full,
                    "name": fn,
                    "repo": _backup_repo_path_for_file(full),
                    "root": root,
                    "kind": ext[1:],
                })
                if len(backups) >= 200:
                    break
            if len(backups) >= 200:
                break
    backups.sort(key=lambda b: (str(b.get("root", "")), str(b.get("file", "")).lower()))
    return {
        "ok": True,
        "mount": mount_result,
        "roots": roots,
        "backups": backups,
    }


def _smb_credentials_dir() -> str:
    """Tmpfs under /run/user/<uid> if it exists; the live `user` has its
    own runtime dir created by systemd-logind. Falls back to /tmp with a
    hard-coded mode 0700 directory.
    """
    uid = os.getuid()
    base = f"/run/user/{uid}"
    if os.path.isdir(base) and os.access(base, os.W_OK):
        d = os.path.join(base, "bsafe-smb")
    else:
        d = os.path.join("/tmp", f"bsafe-smb-{uid}")
    os.makedirs(d, mode=0o700, exist_ok=True)
    try:
        os.chmod(d, 0o700)
    except OSError:
        pass
    return d


def smb_mount_api(body: dict) -> dict:
    if not shutil.which("mount.cifs") and not shutil.which("mount"):
        return {"ok": False, "error": "mount.cifs missing on this image (cifs-utils package not installed)."}
    try:
        server, share = _smb_split_share(body.get("share"))
        user = _smb_validate_optional(body.get("user"), _SMB_USER_MAX, "user")
        pw = _smb_validate_optional(body.get("password"), _SMB_PASS_MAX, "password")
        user, domain = _smb_normalize_user(server, user)
    except ValueError as e:
        return {"ok": False, "error": str(e)}

    share_unc = f"//{server}/{share}"

    # Per-share mount point so multiple shares can coexist.
    mp_name = re.sub(r"[^A-Za-z0-9._-]+", "_", f"{server}__{share}")
    mp = os.path.join(_smb_mount_root(), mp_name)

    # If the share is already mounted at this path, treat as success.
    try:
        with open("/proc/self/mountinfo", "r", encoding="utf-8", errors="replace") as f:
            mountinfo = f.read()
    except OSError:
        mountinfo = ""
    if any(parts[4] == mp for line in mountinfo.splitlines() if line for parts in [line.split(" ", 5)] if len(parts) > 4):
        return {
            "ok": True, "code": 0,
            "stdout": f"Already mounted: {mp}\n",
            "stderr": "",
            "mountpoint": mp,
            "share": share_unc,
        }

    cred_path: str | None = None
    cleanup_cred = False
    if user is not None:
        cred_dir = _smb_credentials_dir()
        # Random suffix; Python's mkstemp gives us O_EXCL+0600.
        import tempfile
        fd, cred_path = tempfile.mkstemp(prefix="cred-", dir=cred_dir, text=True)
        cleanup_cred = True
        try:
            os.fchmod(fd, 0o600)
        except OSError:
            pass
        with os.fdopen(fd, "w", encoding="utf-8") as fp:
            fp.write(f"username={user}\n")
            if domain is not None:
                fp.write(f"domain={domain}\n")
            if pw is not None:
                fp.write(f"password={pw}\n")

    try:
        with _smb_op_lock:
            os.makedirs(mp, mode=0o755, exist_ok=True)
            opts_parts = ["vers=3.0", "iocharset=utf8", "noperm"]
            if cred_path:
                opts_parts.insert(0, f"credentials={cred_path}")
            else:
                opts_parts.insert(0, "guest")
            argv = [
                "mount.cifs",
                share_unc,
                mp,
                "-o", ",".join(opts_parts),
            ]
            code, out, err = run_system_argv(argv, 60)
    finally:
        # Wipe the credentials file even on failure; cifs has read it by now.
        if cleanup_cred and cred_path:
            try:
                os.remove(cred_path)
            except OSError:
                pass

    if code == 0:
        return {
            "ok": True, "code": 0,
            "stdout": out or f"Mounted //{server}/{share} at {mp}\n",
            "stderr": err,
            "mountpoint": mp,
            "share": share_unc,
        }
    # Tear down the empty mount point we just created so a retry with
    # different credentials does not see a stale dir as "already mounted".
    try:
        os.rmdir(mp)
    except OSError:
        pass
    hint = err or out or "mount.cifs failed (no stderr captured)."
    return {
        "ok": False, "code": code,
        "stdout": out, "stderr": err,
        "error": hint.strip().splitlines()[-1] if hint.strip() else "mount.cifs failed",
        "share": share_unc,
    }


# ---------------------------------------------------------------------------
# Network repo mirror: FTP / HTTP(S) via wget
# Mirrors the remote backup directory to a local temp folder so the recovery
# binary can operate on it as a normal local repository path.
# ---------------------------------------------------------------------------

_NET_REPO_ROOT = "/tmp/bsafe-net-repo"
_NET_URL_RE = re.compile(r"^(https?|ftp)://[^\s]{3,600}$", re.IGNORECASE)
_net_repo_lock = threading.Lock()


def net_repo_mount_api(body: dict) -> dict:
    protocol = str(body.get("protocol") or "").lower()
    url = str(body.get("url") or "").strip()
    user = body.get("user")
    password = body.get("password")

    if protocol not in ("ftp", "http", "https"):
        return {"ok": False, "error": "protocol must be ftp, http, or https"}

    if not url:
        return {"ok": False, "error": "url is required"}

    # Normalise: allow ftp:// prefix or bare hostname for FTP
    if protocol == "ftp" and not url.lower().startswith("ftp://"):
        url = "ftp://" + url
    if protocol in ("http", "https") and not url.lower().startswith(("http://", "https://")):
        url = f"{protocol}://" + url

    if not _NET_URL_RE.match(url):
        return {"ok": False, "error": "invalid URL format"}

    # Ensure trailing slash so wget treats it as a directory
    if not url.endswith("/"):
        url += "/"

    if not shutil.which("wget"):
        return {"ok": False, "error": "wget not available on this image"}

    url_hash = hashlib.sha256(url.encode()).hexdigest()[:12]
    mp = os.path.join(_NET_REPO_ROOT, url_hash)

    with _net_repo_lock:
        os.makedirs(mp, exist_ok=True)

        argv = [
            "wget",
            "--mirror",
            "--no-parent",
            "--no-host-directories",
            "--reject", "index.html*",
            "-P", mp,
            "--timeout=30",
            "--tries=3",
            "-q",
        ]

        if user and password:
            if protocol == "ftp":
                argv += [f"--ftp-user={user}", f"--ftp-password={password}"]
            else:
                argv += [f"--http-user={user}", f"--http-password={password}"]
        elif user:
            if protocol == "ftp":
                argv += [f"--ftp-user={user}"]
            else:
                argv += [f"--http-user={user}"]

        argv.append(url)

        code, out, err = run_system_argv(argv, timeout=120)

    # wget returns 0 on success, 8 on server errors, etc.
    # Even with warnings wget may have fetched files; check if the repo database
    # exists. Encrypted repos only have bsafe.bse, so accept either name.
    # The mirror may nest files under path components from the URL, so walk to find it.
    bst_path = None
    for root, _dirs, files in os.walk(mp):
        if "bsafe.bst" in files or "bsafe.bse" in files:
            bst_path = root
            break
    has_files = bst_path is not None or any(os.scandir(mp))

    if code != 0 and not has_files:
        try:
            shutil.rmtree(mp, ignore_errors=True)
        except OSError:
            pass
        hint = (err or out or "wget failed").strip()
        short = hint.splitlines()[-1] if hint else "download failed"
        return {
            "ok": False, "code": code,
            "stdout": out, "stderr": err,
            "error": short,
        }

    repo_path = bst_path or mp
    note = ""
    if not bst_path:
        note = " (warning: bsafe.bst not found in download; check the URL points to the backup folder)"

    try:
        with open(os.path.join(mp, ".bsafe-net-source.json"), "w", encoding="utf-8") as f:
            json.dump({"protocol": protocol, "url": url}, f)
    except OSError:
        pass

    return {
        "ok": True,
        "mountpoint": repo_path,
        "stdout": f"Downloaded from {url} to {repo_path}{note}\n",
        "stderr": err if code != 0 else "",
    }

def _wifi_iwd_active() -> bool:
    if not shutil.which("systemctl"):
        return True
    _code, out, _err = run_system_argv(["systemctl", "is-active", "iwd"], 5)
    return (out or "").strip() == "active"


def _wifi_iwd_journal_hint() -> str:
    if not shutil.which("journalctl"):
        return ""
    _code, out, _err = run_system_argv(
        ["journalctl", "-u", "iwd", "-b", "-n", "6", "--no-pager", "-o", "cat"],
        10,
    )
    lines = [ln.strip() for ln in (out or "").splitlines() if ln.strip()]
    return lines[-1] if lines else ""


def _wifi_iwd_journal_snippet(max_lines: int = 12) -> str:
    if not shutil.which("journalctl"):
        return ""
    _code, out, _err = run_system_argv(
        ["journalctl", "-u", "iwd", "-b", "--no-pager", "-n", str(max_lines), "-o", "short-precise"],
        15,
    )
    return (out or "").strip()


def _wifi_enterprise_error_from_journal() -> str | None:
    blob = _wifi_iwd_journal_snippet(20).lower()
    if not blob:
        return None
    if "unsupported_certificate" in blob:
        return (
            "The RADIUS server TLS certificate was rejected. On this recovery image, "
            "leave “Skip server certificate verification” checked, then disconnect and connect again."
        )
    if "eapfail" in blob or "ieee8021x_failed" in blob:
        if "identity exchange" in blob:
            return (
                "802.1X identity was rejected. Try DOMAIN\\user or user@domain.com as the username "
                "(outer and inner identity must match what your Wi-Fi expects)."
            )
        return "802.1X authentication failed (EAP). Check username, password, and EAP method (PEAP / MSCHAPv2)."
    return None


def _iwd_peap_phase2_method(phase2: str) -> str:
    return {
        "MSCHAPV2": "MSCHAPv2",
        "PAP": "PAP",
        "GTC": "GTC",
        "MD5": "MD5",
    }.get(phase2.upper().strip(), phase2)


def _finalize_iwd_profile(path: str) -> None:
    """iwd often runs as user ``iwd``; root-only 0600 profiles are unreadable."""
    try:
        os.chmod(path, 0o600)
    except OSError:
        pass
    code, _, _ = run_system_argv(["chown", "iwd:iwd", path], 5)
    if code != 0:
        run_system_argv(["chown", "root:iwd", path], 5)
        try:
            os.chmod(path, 0o640)
        except OSError:
            pass


def _wifi_try_dhclient(iface: str) -> bool:
    if not shutil.which("dhclient"):
        return False
    run_system_argv(["dhclient", "-4", "-1", iface], 75)
    return bool(_wifi_iface_ipv4(iface))


def _wifi_driver_probe_once() -> None:
    """Load Wi-Fi drivers and restart iwd if the kernel has wl* but iwd was started too early."""
    probe = "/usr/local/sbin/bsafe-wifi-driver-probe-once"
    if os.path.isfile(probe) and os.access(probe, os.X_OK):
        run_system_argv([probe], 50)
        return
    if shutil.which("rfkill"):
        run_system_argv(["rfkill", "unblock", "wifi"], 10)
        run_system_argv(["rfkill", "unblock", "all"], 10)
    if shutil.which("lspci"):
        _c, lspci_out, _e = run_system_argv(
            ["/bin/sh", "-c", "lspci -nn 2>/dev/null | grep -iE 'network|wireless' || true"],
            12,
        )
        blob = (lspci_out or "").lower()
        if "10ec:c852" in blob or "rtl8852ce" in blob:
            for mod in ("rtw89_core", "rtw89_pci", "rtw89_8852c", "rtw89_8852ce", "rtw88_8852ce"):
                run_system_argv(["modprobe", mod], 12)
        elif "8086" in blob and "0280" in blob:
            for mod in ("iwlwifi", "iwlmvm"):
                run_system_argv(["modprobe", mod], 12)
        else:
            for mod in ("rtw89_8852ce", "iwlwifi", "mt7921e"):
                run_system_argv(["modprobe", mod], 12)
    else:
        for mod in ("rtw89_8852ce", "iwlwifi", "mt7921e"):
            run_system_argv(["modprobe", mod], 12)
    if shutil.which("udevadm"):
        run_system_argv(["udevadm", "trigger", "--subsystem-match=net", "--action=add"], 15)
        run_system_argv(["udevadm", "settle", "--timeout=20"], 25)


def _wifi_kernel_wlan_ifaces() -> list[str]:
    names: list[str] = []
    code, out, _ = run_system_argv(["ip", "-br", "link", "show"], 15)
    for line in (out or "").splitlines():
        parts = line.split()
        if parts and parts[0].startswith("wl"):
            names.append(parts[0])
    try:
        for name in os.listdir("/sys/class/net"):
            if os.path.isdir(os.path.join("/sys/class/net", name, "wireless")):
                if name not in names:
                    names.append(name)
    except OSError:
        pass
    return names


def _wifi_iwd_device_list_has_wlan() -> bool:
    if not shutil.which("iwctl"):
        return False
    _c, out, _e = run_system_argv(["iwctl", "device", "list"], 15)
    return bool(re.search(r"\bw(lan|lp|lx)", out or ""))


def _wifi_iwd_restart_if_needed() -> None:
    """Restart or start iwd when the kernel has wlan* but iwd has not registered the radio yet."""
    if not shutil.which("systemctl"):
        return
    if not _wifi_kernel_wlan_ifaces():
        return
    if _wifi_iwd_device_list_has_wlan():
        return
    if _wifi_iwd_active():
        run_system_argv(["systemctl", "restart", "iwd"], 45)
    else:
        run_system_argv(["systemctl", "reset-failed", "iwd"], 8)
        run_system_argv(["systemctl", "start", "iwd"], 90)
    time.sleep(2.0)


_RESOLVCONF_LIBC_SCRIPT = """#!/bin/sh
set +e
SYSCONFDIR=/etc/resolvconf
VARDIR=/run/resolvconf
KEYDIR="$VARDIR/interface"
HEAD="$SYSCONFDIR/resolv.conf.d/head"
if [ -f /etc/resolvconf.conf ]; then . /etc/resolvconf.conf; fi
: ${resolv_conf:=/run/resolvconf/resolv.conf}
mkdir -p "$KEYDIR" "$(dirname "$resolv_conf")" 2>/dev/null || true
tmp="${resolv_conf}.new"
: >"$tmp" 2>/dev/null || true
[ -f "$HEAD" ] && cat "$HEAD" >>"$tmp" 2>/dev/null || true
if [ -d "$KEYDIR" ]; then
  for f in "$KEYDIR"/*; do
    [ -f "$f" ] || continue
    cat "$f" >>"$tmp" 2>/dev/null || true
  done
fi
[ ! -s "$tmp" ] && printf '%s\\n' 'nameserver 1.1.1.1' 'nameserver 8.8.8.8' >"$tmp" 2>/dev/null || true
mv -f "$tmp" "$resolv_conf" 2>/dev/null || cp -f "$tmp" "$resolv_conf" 2>/dev/null || true
[ -e /etc/resolv.conf ] && [ ! -L /etc/resolv.conf ] && rm -f /etc/resolv.conf 2>/dev/null || true
ln -sf "$resolv_conf" /etc/resolv.conf 2>/dev/null || true
exit 0
"""


def _wifi_ensure_resolvconf_for_iwd() -> None:
    """iwd refuses to start unless openresolv-style /usr/lib/resolvconf/libc exists."""
    libc_dst = "/usr/lib/resolvconf/libc"
    if os.path.isfile(libc_dst) and os.access(libc_dst, os.X_OK):
        return
    try:
        os.makedirs("/usr/lib/resolvconf", exist_ok=True)
        libc_src = "/usr/local/share/bsafe/resolvconf-libc"
        if os.path.isfile(libc_src):
            shutil.copy2(libc_src, libc_dst)
        else:
            with open(libc_dst, "w", encoding="utf-8", newline="\n") as f:
                f.write(_RESOLVCONF_LIBC_SCRIPT)
        os.chmod(libc_dst, 0o755)
        if not os.path.isfile("/etc/resolvconf.conf"):
            with open("/etc/resolvconf.conf", "w", encoding="utf-8", newline="\n") as f:
                f.write("resolv_conf=/run/resolvconf/resolv.conf\n")
    except OSError:
        pass


def _wifi_bootstrap() -> list[str]:
    """Load drivers, resolv.conf, and iwd before scan/connect (live image defers Wi-Fi modules)."""
    notes: list[str] = []
    ready = "/usr/local/sbin/bsafe-wifi-ready"
    if os.path.isfile(ready) and os.access(ready, os.X_OK):
        run_system_argv([ready], 45)
    _wifi_ensure_resolvconf_for_iwd()
    _wifi_driver_probe_once()
    if shutil.which("systemctl") and not _wifi_iwd_active():
        run_system_argv(["systemctl", "reset-failed", "iwd"], 8)
        code, out, err = run_system_argv(["systemctl", "start", "iwd"], 90)
        if code != 0:
            hint = _wifi_iwd_journal_hint()
            msg = (err or out or "could not start iwd").strip()
            if hint and hint not in msg:
                msg = f"{msg}; {hint}"
            notes.append(msg)
        time.sleep(2.0)
    _wifi_driver_probe_once()
    _wifi_iwd_restart_if_needed()
    return notes


def _wifi_wait_for_station(max_sec: float = 55.0) -> tuple[str | None, list[str]]:
    """Poll for a wlan netdev after driver probe (NVMe/udev can delay PCI Wi-Fi for minutes)."""
    notes: list[str] = []
    deadline = time.monotonic() + max_sec
    attempt = 0
    while time.monotonic() < deadline:
        iface, hint = _wifi_station_iface()
        if iface:
            _wifi_iwd_restart_if_needed()
            iface2, _ = _wifi_station_iface()
            return iface2 or iface, notes
        attempt += 1
        if attempt in (1, 4, 8, 12):
            _wifi_driver_probe_once()
            _wifi_iwd_restart_if_needed()
        elif hint and hint not in notes:
            notes.append(hint)
        time.sleep(2.0)
    return None, notes


def _wifi_station_iface() -> tuple[str | None, str]:
    """Find a wireless station from iwd, kernel link data, iw, or sysfs."""
    candidates: list[str] = []
    notes: list[str] = []

    if shutil.which("iwctl"):
        code0, out0, err0 = run_system_argv(["iwctl", "station", "list"], 15)
        if code0 == 0:
            for raw in _clean_iwctl_text(out0).splitlines():
                line = raw.strip()
                low = line.lower()
                if not line or low.startswith("name") or ("station" in low and "mode" in low):
                    continue
                if all(c in "-_= " for c in line):
                    continue
                token = line.split()[0].strip()
                if re.match(r"^[A-Za-z0-9_.:-]{1,64}$", token or ""):
                    candidates.append(token)
        elif err0.strip():
            notes.append(err0.strip())

        code_d, out_d, err_d = run_system_argv(["iwctl", "device", "list"], 15)
        if code_d == 0:
            for raw in _clean_iwctl_text(out_d).splitlines():
                line = raw.strip()
                low = line.lower()
                if not line or ("name" in low and "model" in low):
                    continue
                if all(c in "-_=*> " for c in line.replace(" ", "")):
                    continue
                for token in line.split():
                    if re.match(r"^w(lan|lp|lx)[A-Za-z0-9_.:-]*$", token or ""):
                        candidates.append(token)
                        break
        elif err_d.strip():
            notes.append(err_d.strip())

    code, out, err = run_system_argv(["ip", "-json", "link"], 20)
    if code == 0 and out.strip().startswith("["):
        try:
            links = json.loads(out)
            for it in links:
                if not isinstance(it, dict):
                    continue
                name = str(it.get("ifname") or "")
                if name.startswith(("wlan", "wlp", "wlx")):
                    candidates.append(name)
        except json.JSONDecodeError:
            pass

    code2, out2, _ = run_system_argv(["ip", "-br", "link", "show"], 20)
    for line in (out2 or "").splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0].startswith("wl"):
            candidates.append(parts[0])

    if shutil.which("iw"):
        code3, out3, err3 = run_system_argv(["iw", "dev"], 20)
        if code3 == 0:
            for raw in out3.splitlines():
                line = raw.strip()
                if line.startswith("Interface "):
                    candidates.append(line.split(None, 1)[1].strip())
        elif err3.strip():
            notes.append(err3.strip())

    try:
        for name in os.listdir("/sys/class/net"):
            if os.path.isdir(os.path.join("/sys/class/net", name, "wireless")):
                candidates.append(name)
    except OSError:
        pass

    seen: set[str] = set()
    uniq: list[str] = []
    for name in candidates:
        if name and name not in seen:
            seen.add(name)
            uniq.append(name)
    if uniq:
        uniq.sort(key=lambda n: (not n.startswith(("wlan", "wlp", "wlx", "wl")), n))
        return uniq[0], ""

    hint = "; ".join(n for n in notes if n).strip() or (err or "no wireless station interface found")
    if shutil.which("rfkill"):
        _rc, rfout, rferr = run_system_argv(["rfkill", "list"], 10)
        rf = (rfout or rferr or "").strip()
        if rf:
            hint += f"; rfkill: {rf}"
    return None, hint


def _wifi_prepare_station() -> tuple[str | None, list[str], str]:
    """Best-effort setup before scanning or connecting."""
    notes: list[str] = []
    if not shutil.which("iwctl"):
        return None, notes, "iwctl not found (iwd tools missing on this image)."
    notes.extend(_wifi_bootstrap())
    iface, wait_notes = _wifi_wait_for_station()
    notes.extend(wait_notes)
    if not iface:
        iface, hint = _wifi_station_iface()
        if not iface:
            hint = hint or "no wireless station interface found"
            if _wifi_iwd_active():
                hint += (
                    ". iwd is running but no Wi-Fi adapter is visible yet "
                    "(on some laptops the radio appears several minutes after boot; try Scan again)."
                )
            return None, notes, hint
    code, out, err = run_system_argv(["iwctl", "device", iface, "set-property", "Powered", "on"], 12)
    if code != 0 and (err or out).strip():
        notes.append((err or out).strip())
    return iface, notes, ""


def _clean_iwctl_text(s: object) -> str:
    """Remove terminal colour/control sequences from iwctl output/SSIDs.

    Some iwd/iwctl builds emit ANSI reset codes even when captured by the web
    server. If those leak into the parsed SSID, the UI shows names such as
    "[0m BT" and connect fails because iwd receives the wrong network name.
    """
    t = str(s or "")
    t = _ANSI_RE.sub("", t)
    t = _C0_CONTROL_RE.sub("", t)
    # Defensive cleanup for logs/environments that have already rendered ESC as
    # a visible placeholder before "[0m".
    t = re.sub(r"^(?:\[\])?\[[0-9;?]*m\s*", "", t)
    return t.strip()


def _wifi_iface_has_carrier(iface: str) -> bool:
    code, out, _ = run_system_argv(["ip", "-br", "link", "show", "dev", iface], 8)
    if code != 0 or not (out or "").strip():
        return False
    line = (out or "").strip().lower()
    return "up" in line.split() and "no-carrier" not in line and "dormant" not in line


def _wifi_associated_ssid(iface: str) -> str | None:
    """SSID the radio is trying to use (may still lack 802.1X / DHCP)."""
    code, out, _ = run_system_argv(["iwctl", "station", iface, "show"], 8)
    if code == 0 and (out or "").strip():
        for raw in _clean_iwctl_text(out).splitlines():
            line = raw.strip()
            low = line.lower()
            if "connected network" in low:
                idx = low.index("connected network") + len("connected network")
                rest = _clean_iwctl_text(line[idx:])
                if rest:
                    return rest
    if shutil.which("iw"):
        code2, out2, _ = run_system_argv(["iw", "dev", iface, "info"], 10)
        if code2 == 0:
            for raw in (out2 or "").splitlines():
                line = raw.strip()
                if line.startswith("ssid "):
                    ssid = line.split(None, 1)[1].strip() if len(line.split(None, 1)) > 1 else ""
                    if ssid and ssid != "off/any":
                        return ssid
    return None


def _wifi_connected_ssid(iface: str) -> str | None:
    """SSID only when the interface has an IPv4 address (actually online)."""
    ssid = _wifi_associated_ssid(iface)
    if ssid and _wifi_iface_ipv4(iface):
        return ssid
    return None


def _wifi_networks_from_json(data: object) -> list[dict]:
    out: list[dict] = []
    items: list | None = None
    if isinstance(data, list):
        items = data
    elif isinstance(data, dict):
        for k in ("networks", "results", "stations", "AvailableNetworks", "available_networks"):
            v = data.get(k)
            if isinstance(v, list):
                items = v
                break
    if not items:
        return []
    for it in items:
        if not isinstance(it, dict):
            continue
        ssid = it.get("name") or it.get("Name") or it.get("ssid") or it.get("SSID") or it.get("network") or it.get("ssid_name")
        if ssid is None:
            continue
        ssid_s = _clean_iwctl_text(ssid)
        if not ssid_s.strip():
            continue
        sec = _clean_iwctl_text(it.get("type") or it.get("Type") or it.get("security") or it.get("Security") or it.get("network_type") or "unknown")
        sig_raw = it.get("signal_strength", it.get("SignalStrength", it.get("signal", it.get("Signal", it.get("rssi")))))
        if isinstance(sig_raw, (int, float)):
            val = int(sig_raw)
            bars = max(1, min(4, int(val / 25) + 1 if val >= 0 else int((val + 95) / 22)))
            sig_str = "*" * bars
        else:
            sig_str = _clean_iwctl_text(sig_raw or "**")
        conn = bool(it.get("connected") or it.get("Connected") or it.get("is_connected"))
        out.append({"ssid": ssid_s, "security": sec, "signal": sig_str, "connected": conn})
    return out


def _wifi_networks_from_text(blob: str) -> list[dict]:
    nets: list[dict] = []
    blob = _clean_iwctl_text(blob)
    for raw in blob.splitlines():
        line = raw.rstrip()
        if not line.strip():
            continue
        if "Network name" in line or (line.strip().startswith("Networks") and "name" not in line.lower()):
            continue
        if all(c in "-_= " for c in line.strip()):
            continue
        low = line.strip().lower()
        if low in {"on", "off"}:
            continue
        connected = line.lstrip().startswith(">")
        s = line.strip()
        if s.startswith(">"):
            s = s[1:].strip()
        s = re.sub(r"^\d+\s+", "", s).strip()
        sig_m = re.search(r"(\*+)\s*$", s)
        if not sig_m:
            continue
        sig = sig_m.group(1)
        left = s[: sig_m.start()].rstrip()
        parts = left.rsplit(None, 1)
        if len(parts) < 2:
            continue
        ssid, sec = _clean_iwctl_text(parts[0]), _clean_iwctl_text(parts[1])
        if sec.startswith("*"):
            continue
        if not ssid:
            continue
        nets.append({"ssid": ssid, "security": sec, "signal": sig, "connected": connected})
    return nets


def _wifi_signal_bars_from_dbm(dbm: int) -> str:
    if dbm >= -50:
        bars = 4
    elif dbm >= -65:
        bars = 3
    elif dbm >= -75:
        bars = 2
    else:
        bars = 1
    return "*" * bars


def _wifi_security_from_iw_bss(capability: str, auth_suites: list[str]) -> str:
    cap = (capability or "").lower()
    suites = {s.strip().lower() for s in auth_suites if s and s.strip()}
    if not suites and "privacy" not in cap:
        return "open"
    if any("802.1x" in s or "ieee 802.1x" in s for s in suites):
        return "8021x"
    if any("psk" in s or "sae" in s for s in suites):
        return "psk"
    if suites:
        return "wpa2"
    if "privacy" in cap:
        return "wpa2"
    return "unknown"


def _wifi_networks_from_iw_scan(iface: str) -> list[dict]:
    """Fallback SSID list when iwd get-networks is empty but the kernel driver works."""
    if not shutil.which("iw"):
        return []
    run_system_argv(["iw", "dev", iface, "scan", "trigger"], 10)
    time.sleep(1.2)
    code, out, _err = run_system_argv(["iw", "dev", iface, "scan", "dump"], 18)
    if code != 0 or not (out or "").strip():
        code, out, _err = run_system_argv(["iw", "dev", iface, "scan"], 40)
    if code != 0 or not (out or "").strip():
        return []
    best: dict[str, dict] = {}
    cur_signal: int | None = None
    last_ssid: str | None = None
    cur_cap = ""
    cur_auths: list[str] = []
    for raw in out.splitlines():
        line = raw.rstrip()
        if line.startswith("BSS "):
            cur_signal = None
            last_ssid = None
            cur_cap = ""
            cur_auths = []
            continue
        stripped = line.strip()
        if stripped.startswith("signal:"):
            m = re.search(r"(-?\d+)", stripped)
            if m:
                cur_signal = int(m.group(1))
                if last_ssid and last_ssid in best:
                    best[last_ssid]["signal"] = _wifi_signal_bars_from_dbm(cur_signal)
            continue
        if stripped.startswith("capability:"):
            cur_cap = stripped.split(":", 1)[1].strip()
            continue
        if "Authentication suites:" in stripped:
            cur_auths.append(stripped.split(":", 1)[1].strip())
            continue
        if stripped.startswith("SSID:"):
            ssid = stripped.split(":", 1)[1].strip()
            if not ssid:
                continue
            last_ssid = ssid
            sig = _wifi_signal_bars_from_dbm(cur_signal if cur_signal is not None else -80)
            sec = _wifi_security_from_iw_bss(cur_cap, cur_auths)
            prev = best.get(ssid)
            if prev is None or len(sig) > len(str(prev.get("signal") or "")):
                best[ssid] = {"ssid": ssid, "security": sec, "signal": sig, "connected": False}
            elif prev is not None and prev.get("security") in ("unknown", "wpa2") and sec == "8021x":
                prev["security"] = sec
    return list(best.values())


def _wifi_fetch_networks(iface: str, prep_notes: list[str]) -> tuple[list[dict], list[str]]:
    err_bits: list[str] = [n for n in prep_notes if n]
    run_system_argv(["ip", "link", "set", iface, "up"], 10)
    if not _wifi_iwd_active():
        iw_nets = _wifi_networks_from_iw_scan(iface)
        if iw_nets:
            err_bits.append("SSID list from kernel scan (iwd was not running).")
        return iw_nets, err_bits
    run_system_argv(["iwctl", "device", iface, "set-property", "Powered", "on"], 12)
    _wifi_iwd_restart_if_needed()
    run_system_argv(["iwctl", "station", iface, "scan"], 30)
    networks: list[dict] = []
    for _attempt in range(6):
        if _attempt:
            time.sleep(1.0)
        code_t, out_t, err_t = run_system_argv(["iwctl", "station", iface, "get-networks"], 12)
        if (err_t or "").strip() and "invalid option" not in (err_t or "").lower():
            err_bits.append((err_t or "").strip())
        if code_t == 0 and out_t.strip():
            networks = _wifi_networks_from_text(out_t)
        if networks:
            break
        if _attempt in (3, 7) and shutil.which("iw"):
            run_system_argv(["iw", "dev", iface, "scan"], 25)
    if not networks:
        iw_nets = _wifi_networks_from_iw_scan(iface)
        if iw_nets:
            networks = iw_nets
            err_bits.append("SSID list from kernel scan (iwd cache was empty).")
            if not _wifi_iwd_device_list_has_wlan():
                _wifi_iwd_restart_if_needed()
                run_system_argv(["iwctl", "station", iface, "scan"], 45)
                code_t2, out_t2, _ = run_system_argv(["iwctl", "station", iface, "get-networks"], 15)
                if code_t2 == 0 and out_t2.strip():
                    iwd_nets = _wifi_networks_from_text(out_t2)
                    if iwd_nets:
                        networks = iwd_nets
                        err_bits.append("iwd resynced after kernel scan found SSIDs.")
    return networks, err_bits


def wifi_list_networks_api() -> dict:
    if not shutil.which("iwctl"):
        return {"ok": False, "error": "iwctl not found (iwd tools missing on this image).", "networks": [], "station": None}
    iface, prep_notes, hint = _wifi_prepare_station()
    if not iface:
        return {"ok": False, "error": hint or "no wireless interface", "networks": [], "station": None}
    iwd_active = _wifi_iwd_active()
    with _wifi_op_lock:
        connected_known = _wifi_connected_ssid(iface) if iwd_active else None
        if iwd_active:
            networks, err_bits = _wifi_fetch_networks(iface, prep_notes)
        else:
            err_bits = [n for n in prep_notes if n]
            err_bits.append("iwd is not running; using kernel scan only (connect may fail until iwd starts).")
            networks = _wifi_networks_from_iw_scan(iface)
        for n in networks:
            if connected_known and n.get("ssid") == connected_known:
                n["connected"] = True
    hint_msg = " ".join(err_bits).strip() or None
    if not networks:
        hint_msg = hint_msg or "No networks listed yet (try Scan again, check rfkill, or use a text console)."
    if not iwd_active and not networks:
        extra = "; ".join(n for n in prep_notes if n)
        return {
            "ok": False,
            "error": "iwd is not running and no SSIDs were found.",
            "hint": extra or hint_msg,
            "networks": [],
            "station": iface,
            "iwd_active": False,
        }
    return {
        "ok": True,
        "station": iface,
        "iwd_active": iwd_active,
        "connected_ssid": connected_known,
        "networks": networks,
        "hint": hint_msg,
    }


def _wifi_validate_ssid(s: object) -> str:
    t = _clean_iwctl_text(s)
    if not t or len(t) > _WIFI_SSID_MAX:
        raise ValueError("invalid ssid")
    if "\x00" in t or "\r" in t or "\n" in t:
        raise ValueError("invalid ssid")
    return t


def _wifi_validate_passphrase(s: object | None) -> str | None:
    if s is None:
        return None
    t = str(s)
    if t == "":
        return None
    if len(t) > _WIFI_PASS_MAX:
        raise ValueError("passphrase too long")
    if "\x00" in t:
        raise ValueError("invalid passphrase")
    return t


def _wifi_read_dns_servers() -> list[str]:
    """Nameservers from /etc/resolv.conf (resolvconf + iwd DHCP)."""
    servers: list[str] = []
    try:
        with open("/etc/resolv.conf", encoding="utf-8", errors="replace") as f:
            for line in f:
                parts = line.split()
                if len(parts) >= 2 and parts[0].lower() == "nameserver":
                    servers.append(parts[1])
    except OSError:
        pass
    return servers


def _wifi_iface_ipv4(iface: str) -> list[str]:
    """Return non-loopback IPv4 addresses on iface (empty list if none)."""
    if not iface:
        return []
    code, out, _ = run_system_argv(["ip", "-j", "-4", "addr", "show", "dev", iface], 8)
    if code != 0 or not (out or "").strip():
        return []
    try:
        data = json.loads(out)
    except json.JSONDecodeError:
        return []
    addrs: list[str] = []
    if isinstance(data, list):
        for it in data:
            if not isinstance(it, dict):
                continue
            for ai in it.get("addr_info", []) or []:
                if not isinstance(ai, dict):
                    continue
                family = str(ai.get("family") or "")
                local = str(ai.get("local") or "").strip()
                scope = str(ai.get("scope") or "")
                if family != "inet" or not local or scope == "host":
                    continue
                addrs.append(local)
    return addrs


def _wifi_translate_iwctl_error(stdout: str, stderr: str) -> str | None:
    """Map iwctl exit-1 messages to a human sentence for the kiosk panel."""
    blob = ((stderr or "") + "\n" + (stdout or "")).lower()
    if not blob.strip():
        return None
    if "operation aborted" in blob or "user aborted" in blob:
        return "Connection cancelled."
    if "invalid format" in blob and "passphrase" in blob:
        return "Passphrase is the wrong length for this network."
    if "not found" in blob and "network" in blob:
        return "That network is no longer in range. Scan again and retry."
    if "failed to connect" in blob and "invalid-key" in blob:
        return "Wi-Fi rejected the password (invalid key)."
    if "failed to connect" in blob and "timeout" in blob:
        return "Authentication timed out. Check the password and signal."
    if "failed to connect" in blob:
        return "Wi-Fi could not associate. Check the password and try again."
    if "rfkill" in blob and "soft" in blob:
        return "Wi-Fi is soft-blocked (rfkill). Toggle it on, then retry."
    if "no agent" in blob:
        return "iwd agent unavailable. Try the Scan button again, then connect."
    return None


def _wifi_status_snapshot(iface: str | None) -> dict:
    if not iface:
        return {
            "station": None,
            "iwd_active": False,
            "connected_ssid": None,
            "ip_addresses": [],
        }
    assoc = _wifi_associated_ssid(iface)
    ips = _wifi_iface_ipv4(iface)
    return {
        "station": iface,
        "iwd_active": _wifi_iwd_active(),
        "associated_ssid": assoc,
        "connected_ssid": assoc if ips else None,
        "ip_addresses": ips,
        "dns_servers": _wifi_read_dns_servers() if ips else [],
        "has_carrier": _wifi_iface_has_carrier(iface) if iface else False,
    }


def wifi_status_api() -> dict:
    if not shutil.which("iwctl"):
        return {
            "ok": False,
            "error": "iwctl not found (iwd tools missing on this image).",
            "station": None,
            "iwd_active": False,
            "associated_ssid": None,
            "connected_ssid": None,
            "ip_addresses": [],
        }
    iface, prep_notes, hint = _wifi_prepare_station()
    snap = _wifi_status_snapshot(iface)
    snap["ok"] = bool(iface)
    if not iface and hint:
        snap["error"] = hint
    if prep_notes:
        snap["hint"] = "; ".join(prep_notes)
    return snap


def wifi_disconnect_api() -> dict:
    if not shutil.which("iwctl"):
        return {"ok": False, "error": "iwctl not found (iwd tools missing on this image).", "station": None}
    iface, _prep_notes, hint = _wifi_prepare_station()
    if not iface:
        return {"ok": False, "error": hint or "no wireless interface", "station": None}
    with _wifi_op_lock:
        code, out, err = run_system_argv(["iwctl", "station", iface, "disconnect"], 25)
    snap = _wifi_status_snapshot(iface)
    snap.update({
        "ok": code == 0,
        "code": code,
        "stdout": out,
        "stderr": err,
    })
    return snap


def wifi_connect_api(body: dict) -> dict:
    """
    Associate to SSID and wait until the wlan interface actually has an IPv4
    address. iwctl's exit code only confirms link-layer association; without
    iwd's built-in DHCP (EnableNetworkConfiguration in /etc/iwd/main.conf) the
    interface would stay IP-less and the operator would think nothing
    happened. Polling for an IP turns the API into a single "did Wi-Fi work?"
    answer the UI can present without guessing.
    """
    if not shutil.which("iwctl"):
        return {"ok": False, "error": "iwctl not found (iwd tools missing on this image).", "station": None}
    iface, _prep_notes, hint = _wifi_prepare_station()
    if not iface:
        return {"ok": False, "error": hint or "no wireless interface", "station": None}
    try:
        ssid = _wifi_validate_ssid(body.get("ssid"))
        pw = _wifi_validate_passphrase(body.get("passphrase"))
    except ValueError as e:
        return {"ok": False, "error": str(e), "station": iface}
    with _wifi_op_lock:
        if pw:
            argv = ["iwctl", "--passphrase", pw, "station", iface, "connect", ssid]
        else:
            argv = ["iwctl", "station", iface, "connect", ssid]
        code, out, err = run_system_argv(argv, 60)

    base = {
        "station": iface,
        "code": code,
        "stdout": out,
        "stderr": err,
        "ssid": ssid,
    }

    if code != 0:
        translated = _wifi_translate_iwctl_error(out, err)
        snap = _wifi_status_snapshot(iface)
        base.update(snap)
        base["ok"] = False
        base["stage"] = "associate"
        base["error"] = translated or (
            (err or out or "").strip().splitlines()[-1] if (err or out).strip()
            else "Wi-Fi association failed (no detail from iwctl)."
        )
        return base

    # iwctl returned 0 - associated. Poll up to ~30s for iwd's built-in DHCP.
    deadline = time.monotonic() + 30.0
    last_snap: dict = {}
    while time.monotonic() < deadline:
        last_snap = _wifi_status_snapshot(iface)
        if last_snap.get("ip_addresses"):
            base.update(last_snap)
            base["ok"] = True
            base["stage"] = "online"
            return base
        time.sleep(0.6)

    if _wifi_try_dhclient(iface):
        last_snap = _wifi_status_snapshot(iface)
        if last_snap.get("ip_addresses"):
            base.update(last_snap)
            base["ok"] = True
            base["stage"] = "online"
            base["dhcp_via"] = "dhclient"
            return base

    if not last_snap:
        last_snap = _wifi_status_snapshot(iface)
    base.update(last_snap)
    base["ok"] = False
    base["stage"] = "dhcp"
    base["error"] = (
        "Associated to {0}, but DHCP did not return an IP within 30 s. "
        "Check the AP's DHCP server, or try Disconnect and reconnect."
    ).format(ssid)
    return base


def _ensure_iwd_no_cert_requirement() -> None:
    """Ensure iwd is not configured with a system CA directory that would
    force certificate validation for enterprise profiles that omit CACert.

    On the BSAFE live image the /etc/iwd/main.conf should not set
    SystemCertificateDirectory. If it does, remove it so iwd doesn't
    attempt CA validation when the profile deliberately omits CACert.
    """
    conf_path = "/etc/iwd/main.conf"
    try:
        if not os.path.isfile(conf_path):
            return
        content = open(conf_path, "r", encoding="utf-8", errors="replace").read()
        import re as _re
        cleaned = _re.sub(r"(?m)^SystemCertificateDirectory\s*=.*\n?", "", content)
        if cleaned != content:
            _write_system_file(conf_path, cleaned, mode=0o644)
    except OSError:
        pass


def wifi_connect_enterprise_api(body: dict) -> dict:
    """
    Connect to a WPA2/WPA3-Enterprise (802.1X) network by writing an iwd
    network profile and then triggering connection. Supports EAP-PEAP with
    MSCHAPv2 (the most common AD/NPS/Azure RADIUS method) and EAP-TTLS.
    """
    if not shutil.which("iwctl"):
        return {"ok": False, "error": "iwctl not found (iwd tools missing on this image).", "station": None}
    iface, _prep_notes, hint = _wifi_prepare_station()
    if not iface:
        return {"ok": False, "error": hint or "no wireless interface", "station": None}

    try:
        ssid = _wifi_validate_ssid(body.get("ssid"))
    except ValueError as e:
        return {"ok": False, "error": str(e), "station": iface}

    identity = str(body.get("identity") or "").strip()
    if not identity or len(identity) > 256:
        return {"ok": False, "error": "identity (username) is required", "station": iface}
    if "\x00" in identity or "\n" in identity or "\r" in identity:
        return {"ok": False, "error": "invalid identity", "station": iface}

    password = str(body.get("password") or "")
    if not password:
        return {"ok": False, "error": "password is required for enterprise networks", "station": iface}
    if len(password) > 256 or "\x00" in password or "\n" in password or "\r" in password:
        return {"ok": False, "error": "invalid password", "station": iface}

    eap_method = str(body.get("eapMethod") or "PEAP").upper().strip()
    if eap_method not in ("PEAP", "TTLS", "TLS"):
        return {"ok": False, "error": "eapMethod must be PEAP, TTLS, or TLS", "station": iface}

    phase2 = str(body.get("phase2") or "").upper().strip()
    if not phase2:
        phase2 = "MSCHAPV2" if eap_method == "PEAP" else "MSCHAPV2"
    if phase2 not in ("MSCHAPV2", "PAP", "GTC", "MD5"):
        return {"ok": False, "error": "phase2 must be MSCHAPV2, PAP, GTC, or MD5", "station": iface}

    anon_identity = str(body.get("anonymousIdentity") or "").strip()
    if len(anon_identity) > 256 or "\x00" in anon_identity:
        anon_identity = ""

    skip_raw = body.get("skipCertVerify")
    no_verify_cert = True if skip_raw is None else bool(skip_raw)

    # Build the iwd 8021x network profile.
    # EAP-Identity is the outer (unencrypted) identity. Most AD/NPS RADIUS
    # servers require the real identity in both the outer and inner layers.
    # If anonymousIdentity is set, use it for the outer layer instead.
    outer_identity = anon_identity if anon_identity else identity
    profile_lines = [
        "[Security]",
        f"EAP-Method={eap_method}",
        f"EAP-Identity={outer_identity}",
    ]

    if eap_method == "PEAP":
        # When skipping cert verification: do NOT include CACert or
        # ServerDomainMask. iwd skips all server validation when neither
        # is present. Adding ServerDomainMask actually triggers cert
        # chain validation which fails without a CA bundle.
        if not no_verify_cert:
            profile_lines.append("EAP-PEAP-ServerDomainMask=*")
        profile_lines.append(f"EAP-PEAP-Phase2-Method={_iwd_peap_phase2_method(phase2)}")
        profile_lines.append(f"EAP-PEAP-Phase2-Identity={identity}")
        profile_lines.append(f"EAP-PEAP-Phase2-Password={password}")
    elif eap_method == "TTLS":
        if not no_verify_cert:
            profile_lines.append("EAP-TTLS-ServerDomainMask=*")
        # TTLS Phase2 uses "Tunneled-" prefix for non-EAP methods.
        # iwd expects specific casing: Tunneled-MSCHAPv2, Tunneled-PAP, etc.
        _ttls_method_map = {
            "MSCHAPV2": "Tunneled-MSCHAPv2",
            "PAP": "Tunneled-PAP",
            "GTC": "GTC",
            "MD5": "MD5",
        }
        ttls_phase2 = _ttls_method_map.get(phase2, phase2)
        profile_lines.append(f"EAP-TTLS-Phase2-Method={ttls_phase2}")
        profile_lines.append(f"EAP-TTLS-Phase2-Identity={identity}")
        profile_lines.append(f"EAP-TTLS-Phase2-Password={password}")
    elif eap_method == "TLS":
        if not no_verify_cert:
            profile_lines.append("EAP-TLS-ServerDomainMask=*")
        profile_lines.append("EAP-TLS-ClientCert=/var/lib/iwd/client.pem")
        profile_lines.append("EAP-TLS-ClientKey=/var/lib/iwd/client-key.pem")

    profile_lines.append("")
    profile_lines.append("[Settings]")
    profile_lines.append("AutoConnect=true")
    profile_lines.append("")

    # Sanitize SSID for the filename (iwd uses the SSID verbatim but hex-encodes
    # non-printable bytes; for simple ASCII SSIDs the filename is <ssid>.8021x).
    # Hex-encode if the SSID contains path-dangerous characters.
    safe_ssid_fn = ssid
    if any(ord(c) < 32 or ord(c) > 126 or c in "/\\" for c in ssid) or ssid in (".", "..") or ssid.startswith("."):
        safe_ssid_fn = "=" + ssid.encode("utf-8").hex()

    iwd_dir = "/var/lib/iwd"
    profile_path = os.path.join(iwd_dir, f"{safe_ssid_fn}.8021x")

    # Drop stale profiles so iwd does not reuse old PEAP/cert settings after a UI change.
    for suffix in (".8021x", ".psk", ".open"):
        stale = os.path.join(iwd_dir, f"{safe_ssid_fn}{suffix}")
        if os.path.isfile(stale):
            try:
                os.remove(stale)
            except OSError:
                pass

    # Final safety check: ensure the resolved path is still under iwd_dir
    real_iwd = os.path.realpath(iwd_dir)
    real_profile = os.path.realpath(os.path.dirname(profile_path))
    if real_profile != real_iwd and not real_profile.startswith(real_iwd + "/"):
        return {"ok": False, "error": "invalid SSID for profile path", "station": iface}

    try:
        _write_system_file(profile_path, "\n".join(profile_lines), mode=0o600)
        _finalize_iwd_profile(profile_path)
        run_system_argv(["chown", "-R", "iwd:iwd", iwd_dir], 8)
    except OSError as e:
        return {"ok": False, "error": f"could not write iwd profile: {e}", "station": iface}

    _ensure_iwd_no_cert_requirement()

    # Disconnect and reconnect (do not restart iwd — that drops scans and breaks the UI).
    with _wifi_op_lock:
        run_system_argv(["iwctl", "station", iface, "disconnect"], 20)
        time.sleep(0.4)
        code, out, err = run_system_argv(
            ["iwctl", "station", iface, "connect", ssid], 120
        )

    base: dict = {
        "station": iface,
        "code": code,
        "stdout": out,
        "stderr": err,
        "ssid": ssid,
        "profilePath": profile_path,
    }

    if code != 0:
        translated = _wifi_translate_iwctl_error(out, err)
        snap = _wifi_status_snapshot(iface)
        base.update(snap)
        base["ok"] = False
        base["stage"] = "associate"
        # Build a detailed error for enterprise failures
        raw_err = (err or out or "").strip()
        journal_hint = _wifi_enterprise_error_from_journal()
        if journal_hint:
            detail = journal_hint
        elif translated:
            detail = translated
        elif raw_err:
            detail = raw_err.splitlines()[-1]
        else:
            detail = "802.1X authentication failed. Check your credentials and EAP settings."
        detail += f" (profile: {profile_path})"
        base["error"] = detail
        return base

    # Poll for IP (802.1X + DHCP). Fail fast if iwd logs EAP errors.
    deadline = time.monotonic() + 55.0
    last_snap: dict = {}
    while time.monotonic() < deadline:
        journal_hint = _wifi_enterprise_error_from_journal()
        if journal_hint and not _wifi_iface_ipv4(iface):
            base.update(_wifi_status_snapshot(iface))
            base["ok"] = False
            base["stage"] = "eap"
            base["error"] = journal_hint
            return base
        last_snap = _wifi_status_snapshot(iface)
        if last_snap.get("ip_addresses"):
            base.update(last_snap)
            base["ok"] = True
            base["stage"] = "online"
            return base
        time.sleep(0.8)

    if _wifi_try_dhclient(iface):
        last_snap = _wifi_status_snapshot(iface)
        if last_snap.get("ip_addresses"):
            base.update(last_snap)
            base["ok"] = True
            base["stage"] = "online"
            base["dhcp_via"] = "dhclient"
            return base

    if not last_snap:
        last_snap = _wifi_status_snapshot(iface)
    base.update(last_snap)
    journal_hint = _wifi_enterprise_error_from_journal()
    if journal_hint and not last_snap.get("ip_addresses"):
        base["ok"] = False
        base["stage"] = "eap"
        base["error"] = journal_hint
        return base
    base["ok"] = False
    base["stage"] = "dhcp"
    assoc = last_snap.get("associated_ssid") or ssid
    base["error"] = (
        "Link to {0} is up but no IP address was assigned within 45 s. "
        "If 802.1X was failing, enable “Skip server certificate verification”, check DOMAIN\\user format, then retry."
    ).format(assoc)
    return base


def run_recovery_argv(argv: list[str]) -> tuple[int, str, str]:
    # Restore / full verify can run for hours.
    p = subprocess.run(
        argv,
        capture_output=True,
        text=True,
        timeout=None,
        env={**os.environ, "LC_ALL": "C.UTF-8"},
    )
    return p.returncode, p.stdout or "", p.stderr or ""


CLI_ALLOWED_PROGRAMS = ("bsafe-recovery", "bsafe")
CLI_MAX_COMMAND_LEN = 8192
CLI_MAX_ARGS = 64
CLI_MAX_ARG_LEN = 4096


def parse_cli_command(raw: str) -> list[str]:
    """Parse a typed `bsafe-recovery ...` command line into argv.

    Uses ``shlex.split`` (POSIX mode) so quoted strings and backslash escapes
    work the way the operator expects from a real shell, but no actual shell
    runs and metacharacters like ``$()``, backticks, ``;``, ``&&``, ``|``, and
    ``>`` carry no special meaning. The first token must be ``bsafe-recovery``
    (or its alias ``bsafe``); we replace it with the validated absolute binary
    path so an attacker cannot point us at a shadowed PATH.

    Raises ``ValueError`` with a human-readable message on bad input. The
    message is shown verbatim in the recovery UI.
    """
    if not isinstance(raw, str):
        raise ValueError("command must be a string")
    text = raw.strip()
    if not text:
        raise ValueError("empty command")
    if len(text) > CLI_MAX_COMMAND_LEN:
        raise ValueError(f"command too long (max {CLI_MAX_COMMAND_LEN} chars)")
    if "\x00" in text:
        raise ValueError("command contains a NUL byte")
    if "\n" in text or "\r" in text:
        raise ValueError("command must be a single line")
    try:
        # Use a tweaked shlex so backslashes are kept literal (Windows-style
        # paths like ``D:\Backups`` and ``\\server\share`` are common in the
        # recovery UI). Quotes are still honoured; whitespace splits tokens.
        lex = shlex.shlex(text, posix=True)
        lex.whitespace_split = True
        lex.commenters = ""
        lex.escape = ""
        argv = list(lex)
    except ValueError as e:
        raise ValueError(f"could not parse command: {e}") from e
    if not argv:
        raise ValueError("empty command")
    if len(argv) > CLI_MAX_ARGS:
        raise ValueError(f"too many arguments (max {CLI_MAX_ARGS})")
    program = argv[0]
    if "/" in program or "\\" in program:
        # We always exec the validated absolute BSAFE_BIN, so a path-prefixed
        # name would be silently rewritten and confuse operators. Reject it.
        raise ValueError("first word must be just 'bsafe-recovery' (no path)")
    if program not in CLI_ALLOWED_PROGRAMS:
        allowed = " or ".join(CLI_ALLOWED_PROGRAMS)
        raise ValueError(f"only {allowed} is allowed as the first word")
    for i, arg in enumerate(argv):
        if not isinstance(arg, str):
            raise ValueError(f"argument {i} is not a string")
        if len(arg) > CLI_MAX_ARG_LEN:
            raise ValueError(f"argument {i} too long (max {CLI_MAX_ARG_LEN} chars)")
        if "\x00" in arg:
            raise ValueError(f"argument {i} contains a NUL byte")
    return [BSAFE_BIN] + argv[1:]


def spawn_recovery_streaming(argv: list[str]):
    """
    Audit W4.18: Restore and full-verify previously buffered all stdout/stderr
    until the child exited (could be hours), so the operator saw a frozen
    "Running..." until completion. This launcher uses Popen with line-buffered
    text pipes and merges stderr into stdout so a single reader returns lines
    in the order bsafe-recovery emitted them.

    bsafe-recovery already prints "Restored N MiB / M MiB" progress every 512
    MiB and per-pack progress when --restore-pack-order is used, so the caller
    just needs to forward each line as a server-sent NDJSON record.
    """
    return subprocess.Popen(
        argv,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
        env={**os.environ, "LC_ALL": "C.UTF-8"},
    )


# ---------------------------------------------------------------------------
# Local directory browser API
# GET /api/v1/browse/local?path=...  GET /api/v1/browse/locations
# ---------------------------------------------------------------------------

_BROWSE_SAFE_ROOTS = ("/media/", "/mnt/", "/run/media/", "/tmp/bsafe-net-repo/", "/home/")


def _browse_path_allowed(p: str) -> bool:
    rp = os.path.realpath(p)
    for root in _BROWSE_SAFE_ROOTS:
        canon = root.rstrip("/")
        if rp == canon or rp.startswith(canon + "/"):
            return True
    return False


def browse_local_dir(raw_path: str) -> dict:
    """List a local directory's contents for the web-based file browser."""
    p = raw_path.strip() if raw_path else ""
    if not p:
        return browse_network_locations()

    try:
        rp = os.path.realpath(p)
    except OSError:
        return {"ok": False, "error": "invalid path"}

    if not _browse_path_allowed(rp):
        return {"ok": False, "error": "path outside allowed roots"}

    if not os.path.isdir(rp):
        return {"ok": False, "error": "not a directory"}

    entries: list[dict] = []
    try:
        with os.scandir(rp) as it:
            for entry in it:
                try:
                    is_dir = entry.is_dir(follow_symlinks=True)
                    stat = entry.stat(follow_symlinks=True)
                    entries.append({
                        "name": entry.name,
                        "isDir": is_dir,
                        "size": stat.st_size if not is_dir else 0,
                        "mtime": int(stat.st_mtime),
                    })
                except (OSError, PermissionError):
                    entries.append({"name": entry.name, "isDir": False, "size": 0, "mtime": 0, "error": True})
    except (OSError, PermissionError) as e:
        return {"ok": False, "error": f"cannot read directory: {e}"}

    entries.sort(key=lambda x: (not x["isDir"], x["name"].lower()))
    return {"ok": True, "path": rp, "entries": entries}


def browse_network_locations() -> dict:
    """Return available network mount roots for the file browser sidebar."""
    locations: list[dict] = []
    smb_root = _smb_mount_root()
    if os.path.isdir(smb_root):
        try:
            subs = [e.name for e in os.scandir(smb_root) if e.is_dir()]
        except OSError:
            subs = []
        for s in sorted(subs):
            locations.append({"name": f"SMB: {s.replace('__', '/')}", "path": os.path.join(smb_root, s), "type": "smb"})
        if not subs:
            locations.append({"name": "SMB Shares (none mounted)", "path": smb_root, "type": "smb", "empty": True})

    net_root = _NET_REPO_ROOT
    if os.path.isdir(net_root):
        try:
            subs = [e.name for e in os.scandir(net_root) if e.is_dir()]
        except OSError:
            subs = []
        for s in sorted(subs):
            locations.append({"name": f"FTP/HTTP: {s[:12]}", "path": os.path.join(net_root, s), "type": "net"})

    usb_root = _USB_MOUNT_ROOT
    if os.path.isdir(usb_root):
        try:
            subs = [e.name for e in os.scandir(usb_root) if e.is_dir()]
        except OSError:
            subs = []
        for s in sorted(subs):
            locations.append({"name": f"USB: {s}", "path": os.path.join(usb_root, s), "type": "usb"})

    return {"ok": True, "locations": locations}


def browse_sources() -> dict:
    """Return categorised file browser sources for the sidebar."""
    sources: dict[str, list[dict]] = {"local": [], "usb": [], "smb": [], "ftp": [], "http": []}

    # Fresh recovery boots may not have mounted removable media yet. Populate
    # /media/bsafe before the sidebar is rendered so USB does not look empty.
    automount_usb_volumes()

    # Local internal drives (mounted non-removable partitions)
    code, out, _ = run_system_argv(
        ["lsblk", "-J", "-p", "-o", "NAME,PATH,MOUNTPOINTS,LABEL,FSTYPE,SIZE,RM,HOTPLUG,TRAN,TYPE"], 30
    )
    if code == 0 and out.strip():
        try:
            tree = json.loads(out)
        except (json.JSONDecodeError, ValueError):
            tree = {}
        def walk_sources(items: list | None, removable_parent: bool = False) -> None:
            if not items:
                return
            for node in items:
                if not isinstance(node, dict):
                    continue
                rm = str(node.get("rm") or "").lower() in {"1", "true"}
                hp = str(node.get("hotplug") or "").lower() in {"1", "true"}
                tran = str(node.get("tran") or "").lower()
                is_removable = removable_parent or rm or hp or tran == "usb"
                typ = str(node.get("type") or "").lower()
                if typ in {"part", "disk", "lvm"} and str(node.get("fstype") or ""):
                    for mp in _mountpoint_list(node):
                        if mp in ("/", "/boot", "/boot/efi") or mp.startswith("/run/live"):
                            continue
                        label = node.get("label") or node.get("name") or ""
                        size = node.get("size") or ""
                        fstype = node.get("fstype") or ""
                        entry = {"name": label or os.path.basename(mp), "path": mp, "size": size, "fstype": fstype}
                        sources["usb" if is_removable else "local"].append(entry)
                walk_sources(node.get("children"), is_removable)

        walk_sources(tree.get("blockdevices"))

    # USB (auto-mounted via our mount logic)
    usb_root = _USB_MOUNT_ROOT
    if os.path.isdir(usb_root):
        try:
            for e in sorted(os.scandir(usb_root), key=lambda x: x.name):
                if e.is_dir():
                    sources["usb"].append({"name": e.name, "path": e.path})
        except OSError:
            pass

    def dedupe(items: list[dict]) -> list[dict]:
        seen: set[str] = set()
        out: list[dict] = []
        for item in items:
            path = str(item.get("path") or "")
            if not path or path in seen:
                continue
            seen.add(path)
            out.append(item)
        return out

    sources["local"] = dedupe(sources["local"])
    sources["usb"] = dedupe(sources["usb"])

    # Always expose stable entry points even before anything is mounted. This
    # keeps the picker navigable on fresh boots where lsblk has not reported
    # user-mounted volumes yet, or where a USB stick is plugged in after the UI
    # first opens.
    if os.path.isdir("/mnt") and not any(str(x.get("path") or "") == "/mnt" for x in sources["local"]):
        sources["local"].insert(0, {"name": "Mounted drives", "path": "/mnt"})
    if os.path.isdir("/media") and not any(str(x.get("path") or "") == "/media" for x in sources["local"]):
        sources["local"].append({"name": "Media", "path": "/media"})
    if os.path.isdir(_USB_MOUNT_ROOT) and not any(str(x.get("path") or "") == _USB_MOUNT_ROOT for x in sources["usb"]):
        sources["usb"].insert(0, {"name": "USB drives", "path": _USB_MOUNT_ROOT})

    # Mounted SMB shares
    smb_root = _smb_mount_root()
    if os.path.isdir(smb_root):
        try:
            for e in sorted(os.scandir(smb_root), key=lambda x: x.name):
                if e.is_dir():
                    display = e.name.replace("__", "/")
                    sources["smb"].append({"name": display, "path": e.path})
        except OSError:
            pass

    # FTP/HTTP repos
    net_root = _NET_REPO_ROOT
    if os.path.isdir(net_root):
        try:
            for e in sorted(os.scandir(net_root), key=lambda x: x.name):
                if e.is_dir():
                    proto = ""
                    meta_path = os.path.join(e.path, ".bsafe-net-source.json")
                    try:
                        with open(meta_path, "r", encoding="utf-8") as f:
                            meta = json.load(f)
                        proto = str(meta.get("protocol") or "").lower()
                    except (OSError, ValueError, TypeError):
                        proto = ""
                    bucket = "ftp" if proto == "ftp" else "http"
                    sources[bucket].append({"name": e.name[:16], "path": e.path})
        except OSError:
            pass

    return {"ok": True, "sources": sources}


# ---------------------------------------------------------------------------
# Disk editor API (Linux: sfdisk + parted + mkfs; WinPE can mirror the same
# JSON from diskpart + PowerShell so one web bundle stays layout-identical).
# GET /api/v1/disks/layout  POST /api/v1/disks/apply
# ---------------------------------------------------------------------------

_DISK_BASE_RE = re.compile(
    r"^/dev/(?:sd[a-z]+|vd[a-z]+|nvme\d+n\d+|mmcblk\d+|dasd[a-z]+)$",
)
_PART_NODE_RE = re.compile(
    r"^/dev/(?:sd[a-z]+\d+|vd[a-z]+\d+|nvme\d+n\d+p\d+|mmcblk\d+p\d+|dasd[a-z]+\d+)$",
)


def _disk_realpath_ok(path: str) -> str | None:
    try:
        rp = os.path.realpath(path)
    except OSError:
        return None
    if _DISK_BASE_RE.match(rp):
        return rp
    return None


def _part_realpath_ok(path: str) -> str | None:
    try:
        rp = os.path.realpath(path)
    except OSError:
        return None
    if _PART_NODE_RE.match(rp):
        return rp
    return None


def _live_sensitive_mount(mp: str) -> bool:
    if not mp:
        return False
    if mp in ("/", "/boot", "/boot/efi"):
        return True
    if mp.startswith("/run/live/"):
        return True
    return False


def _lsblk_node_dev_path(n: dict) -> str | None:
    """Stable /dev/… path for lsblk rows (PATH is absent on some util-linux builds)."""
    path = n.get("path")
    if isinstance(path, str) and path.startswith("/dev/"):
        cand = path
    else:
        name = n.get("name")
        if not isinstance(name, str) or not name:
            return None
        cand = "/dev/" + name
    try:
        return os.path.realpath(cand)
    except OSError:
        return cand


def _lsblk_mounts_and_fstypes() -> tuple[dict[str, list[str]], dict[str, str]]:
    """Single lsblk pass: canonical path -> mountpoints, and partition -> FSTYPE."""
    code, out, _ = run_system_argv(
        ["lsblk", "-J", "-o", "PATH,NAME,MOUNTPOINTS,MOUNTPOINT,TYPE,FSTYPE"], 45
    )
    by_node: dict[str, list[str]] = {}
    fstypes: dict[str, str] = {}
    if code != 0 or not out.strip():
        return by_node, fstypes
    try:
        data = json.loads(out)
    except json.JSONDecodeError:
        return by_node, fstypes

    def walk(nodes: list | None) -> None:
        for n in nodes or []:
            dev_key = _lsblk_node_dev_path(n)
            if not dev_key:
                walk(n.get("children"))
                continue
            if (n.get("type") or "").lower() == "part":
                fs = n.get("fstype")
                if isinstance(fs, str) and fs.strip():
                    fstypes[dev_key] = fs.strip()
            mps: list[str] = []
            if n.get("mountpoint"):
                mps.append(str(n["mountpoint"]))
            raw = n.get("mountpoints")
            if isinstance(raw, list):
                for m in raw:
                    if m:
                        mps.append(str(m))
            if mps:
                prev = by_node.setdefault(dev_key, [])
                for m in mps:
                    if m and m not in prev:
                        prev.append(m)
            walk(n.get("children"))

    walk(data.get("blockdevices"))
    for k in list(by_node.keys()):
        by_node[k].sort()
    return by_node, fstypes


def _lsblk_collect_mounts_by_node() -> dict[str, list[str]]:
    mounts, _fst = _lsblk_mounts_and_fstypes()
    return mounts


def _partition_number_for_node(part_path: str) -> int | None:
    code, out, _ = run_system_argv(["lsblk", "-no", "PARTN", part_path], 15)
    if code != 0:
        return None
    t = (out or "").strip()
    if not t.isdigit():
        return None
    return int(t)


def _base_disk_for_partition(part_path: str) -> str | None:
    code, out, _ = run_system_argv(["lsblk", "-ndo", "PKNAME", part_path], 15)
    base = (out or "").strip()
    if not base:
        return None
    cand = "/dev/" + base if not base.startswith("/dev/") else base
    return _disk_realpath_ok(cand)


def _sfdisk_json(disk_path: str) -> tuple[dict | None, str]:
    """Returns (parsed JSON or None, stderr/error message)."""
    code, out, err = run_system_argv(["sfdisk", "--json", disk_path], 60)
    if code != 0 or not out.strip():
        return None, (err or "").strip()
    try:
        return json.loads(out), ""
    except json.JSONDecodeError:
        return None, "invalid JSON from sfdisk"


def _pt_int(pt: dict, *keys: str, default: int = 0) -> int:
    for k in keys:
        if k not in pt:
            continue
        v = pt.get(k)
        try:
            return int(v)
        except (TypeError, ValueError):
            continue
    return default


def _free_gaps_sectors(pt: dict) -> list[dict]:
    sector_size = max(512, _pt_int(pt, "sectorsize", "sector-size", "sector_size", default=512))
    first_lba = _pt_int(pt, "first-lba", "firstlba", "sectors-first", default=2048)
    last_lba = _pt_int(pt, "last-lba", "lastlba", "sectors-last", default=0)
    if last_lba <= 0:
        total = _pt_int(pt, "sectors-total", "sectors", default=0)
        if total > first_lba:
            last_lba = total - 1
    parts_raw = pt.get("partitions")
    if not isinstance(parts_raw, list) or last_lba <= 0:
        return []
    parts: list[tuple[int, int]] = []
    for p in parts_raw:
        if not isinstance(p, dict):
            continue
        st = _pt_int(p, "start", default=-1)
        sz = _pt_int(p, "size", default=0)
        if st < 0 or sz <= 0:
            continue
        parts.append((st, st + sz - 1))
    parts.sort(key=lambda x: x[0])
    gaps: list[dict] = []
    cur = first_lba
    for st, en in parts:
        if st > cur:
            gaps.append(
                {
                    "startSector": cur,
                    "endSector": st - 1,
                    "sectors": st - cur,
                    "sizeBytes": (st - cur) * sector_size,
                }
            )
        cur = max(cur, en + 1)
    if cur <= last_lba:
        gaps.append(
            {
                "startSector": cur,
                "endSector": last_lba,
                "sectors": last_lba - cur + 1,
                "sizeBytes": (last_lba - cur + 1) * sector_size,
            }
        )
    return gaps


def _gpt_type_label(type_uuid: str | None) -> str:
    if not type_uuid:
        return ""
    u = type_uuid.upper().replace(" ", "")
    known = {
        "C12A7328-F81F-11D2-BA4B-00A0C93EC93B": "EFI System",
        "E3C9E316-0B5C-4DB8-8076-92D3330A7C17": "Microsoft reserved",
        "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7": "Microsoft basic data",
        "21686148-6449-6E6F-744E-656564454649": "BIOS boot",
        "0FC63DAF-8483-4772-8E79-3D69D8477DE4": "Linux data",
        "0657FD6D-A4AB-43C4-84E5-0933C84B4F4F": "Linux swap",
    }
    return known.get(u, "")


def disk_layout_linux() -> dict:
    """
    Canonical layout for the Disks tab. WinPE should return the same keys
    (backend: \"winpe\") using diskpart/list volume output mapped here.
    """
    mounts_by_node, fstype_by_node = _lsblk_mounts_and_fstypes()
    code, out, err = run_system_argv(
        [
            "lsblk",
            "-J",
            "-b",
            "-o",
            "NAME,PATH,SIZE,TYPE,MODEL,PTTYPE,FSTYPE,PARTN",
        ],
        60,
    )
    tree = None
    if code == 0 and out.strip():
        try:
            tree = json.loads(out)
        except json.JSONDecodeError:
            tree = None
    augment_lsblk_windows_familiar(tree)
    disks: list[dict] = []
    disk_index = 0
    bd = (tree or {}).get("blockdevices") if isinstance(tree, dict) else None
    if not isinstance(bd, list):
        bd = []

    for n in bd:
        if (n.get("type") or "").lower() != "disk":
            continue
        path = n.get("path")
        if not isinstance(path, str):
            path = "/dev/" + str(n.get("name") or "")
        disk_path = _disk_realpath_ok(path)
        if not disk_path:
            continue
        size_b = n.get("size")
        try:
            size_bytes = int(size_b) if size_b is not None else 0
        except (TypeError, ValueError):
            size_bytes = 0
        model = str(n.get("model") or "").strip() or "Disk"
        pttype = str(n.get("pttype") or "").lower() or "unknown"

        sj, sfdisk_err = _sfdisk_json(disk_path)
        pt = (sj or {}).get("partitiontable") if isinstance(sj, dict) else None
        pt = pt if isinstance(pt, dict) else {}
        sector_size = max(512, _pt_int(pt, "sectorsize", "sector-size", "sector_size", default=512))
        parts_out: list[dict] = []
        disk_live_locked = False
        if isinstance(pt.get("partitions"), list):
            for p in pt["partitions"]:
                if not isinstance(p, dict):
                    continue
                node = p.get("node")
                if not isinstance(node, str):
                    continue
                ppath = _part_realpath_ok(node)
                if not ppath:
                    continue
                st = _pt_int(p, "start", default=0)
                sz = _pt_int(p, "size", default=0)
                mps = mounts_by_node.get(ppath, [])
                if any(_live_sensitive_mount(m) for m in mps):
                    disk_live_locked = True
                part_n = _partition_number_for_node(ppath)
                type_u = p.get("type")
                type_s = str(type_u) if type_u else ""
                if part_n is None or part_n < 1:
                    continue
                vol_fs = fstype_by_node.get(ppath, "")
                parts_out.append(
                    {
                        "number": part_n,
                        "path": ppath,
                        "startSector": st,
                        "sizeSectors": sz,
                        "sizeBytes": sz * sector_size,
                        "gptType": type_s,
                        "gptTypeLabel": _gpt_type_label(type_s),
                        "name": str(p.get("name") or ""),
                        "volumeFs": vol_fs,
                        "mountpoints": mps,
                        "mounted": len(mps) > 0,
                        "liveLocked": any(_live_sensitive_mount(m) for m in mps),
                    }
                )

        # Fallback: if sfdisk failed but lsblk reports children (partitions),
        # populate from lsblk data so we still show partitions correctly.
        if not parts_out and not sj:
            lsblk_children = n.get("children")
            if isinstance(lsblk_children, list):
                for child in lsblk_children:
                    if not isinstance(child, dict):
                        continue
                    if (child.get("type") or "").lower() != "part":
                        continue
                    child_path = child.get("path")
                    if not isinstance(child_path, str):
                        child_path = "/dev/" + str(child.get("name") or "")
                    ppath = _part_realpath_ok(child_path)
                    if not ppath:
                        continue
                    child_size = 0
                    try:
                        child_size = int(child.get("size") or 0)
                    except (TypeError, ValueError):
                        pass
                    mps = mounts_by_node.get(ppath, [])
                    if any(_live_sensitive_mount(m) for m in mps):
                        disk_live_locked = True
                    partn_raw = child.get("partn")
                    part_n = None
                    if partn_raw is not None:
                        try:
                            part_n = int(partn_raw)
                        except (TypeError, ValueError):
                            pass
                    if part_n is None or part_n < 1:
                        part_n = _partition_number_for_node(ppath)
                    if part_n is None or part_n < 1:
                        continue
                    vol_fs = str(child.get("fstype") or "") or fstype_by_node.get(ppath, "")
                    parts_out.append(
                        {
                            "number": part_n,
                            "path": ppath,
                            "startSector": 0,
                            "sizeSectors": child_size // sector_size if sector_size else 0,
                            "sizeBytes": child_size,
                            "gptType": "",
                            "gptTypeLabel": "",
                            "name": "",
                            "volumeFs": vol_fs,
                            "mountpoints": mps,
                            "mounted": len(mps) > 0,
                            "liveLocked": any(_live_sensitive_mount(m) for m in mps),
                        }
                    )

        parts_out.sort(key=lambda x: int(x.get("number") or 0))

        has_partitions = len(parts_out) > 0
        has_known_pttype = pttype not in ("unknown", "")
        free_regions = _free_gaps_sectors(pt) if pt else []
        disks.append(
            {
                "index": disk_index,
                "path": disk_path,
                "model": model,
                "sizeBytes": size_bytes,
                "partitionStyle": pttype.upper() if pttype else "UNKNOWN",
                "sectorSize": sector_size,
                "layoutOk": bool(sj) or has_partitions or has_known_pttype,
                "sfdiskOk": bool(sj),
                "sfdiskErr": sfdisk_err if not sj else "",
                "liveSystemDisk": disk_live_locked,
                "partitions": parts_out,
                "freeRegions": free_regions,
            }
        )
        disk_index += 1

    return {
        "ok": code == 0 and tree is not None,
        "backend": "linux",
        "disks": disks,
        "stderr": err if code != 0 else "",
        "error": None if code == 0 and tree is not None else "lsblk failed",
    }


def _disk_hosts_live_recovery_session(disk: str) -> bool:
    mounts = _lsblk_collect_mounts_by_node()
    for node, mps in mounts.items():
        if _base_disk_for_partition(node) != disk:
            continue
        if any(_live_sensitive_mount(m) for m in mps):
            return True
    return False


def _body_int_nonbool(v: object, label: str) -> int:
    """Reject bool and non-integral floats (JSON quirks)."""
    if isinstance(v, bool):
        raise ValueError(f"invalid {label}")
    if isinstance(v, int):
        return v
    if isinstance(v, float) and v.is_integer():
        return int(v)
    raise ValueError(f"{label} must be an integer")


_DISK_FS_CHOICES = {
    "ext4": {
        "parted": "ext4",
        "mkfs": ["mkfs.ext4", "-F", "-L", "{label}", "{part}"],
        "check": ["e2fsck", "-n", "-f", "{part}"],
        "ok_codes": {0, 1, 2},
    },
    "xfs": {
        "parted": "xfs",
        "mkfs": ["mkfs.xfs", "-f", "-L", "{label}", "{part}"],
        "check": ["xfs_repair", "-n", "{part}"],
        "ok_codes": {0},
    },
    "btrfs": {
        "parted": "btrfs",
        "mkfs": ["mkfs.btrfs", "-f", "-L", "{label}", "{part}"],
        "check": ["btrfs", "check", "--readonly", "{part}"],
        "ok_codes": {0},
    },
    "fat32": {
        "parted": "fat32",
        "mkfs": ["mkfs.vfat", "-F", "32", "-n", "{label}", "{part}"],
        "check": ["fsck.vfat", "-n", "{part}"],
        "ok_codes": {0, 1},
    },
    "exfat": {
        "parted": "fat32",
        "mkfs": ["mkfs.exfat", "-n", "{label}", "{part}"],
        "check": ["fsck.exfat", "-n", "{part}"],
        "ok_codes": {0, 1},
    },
    "ntfs": {
        "parted": "ntfs",
        "mkfs": ["mkfs.ntfs", "-F", "-L", "{label}", "{part}"],
        "check": ["ntfsfix", "-n", "{part}"],
        "ok_codes": {0},
    },
    "swap": {
        "parted": "linux-swap",
        "mkfs": ["mkswap", "-L", "{label}", "{part}"],
        "check": [],
        "ok_codes": {0},
    },
    "hfsplus": {
        "parted": "hfs+",
        "mkfs": ["mkfs.hfsplus", "-v", "{label}", "{part}"],
        "check": ["fsck.hfsplus", "-n", "{part}"],
        "ok_codes": {0},
    },
}


def _disk_fs_choice(raw: object) -> str:
    fs = str(raw or "").strip().lower()
    aliases = {"vfat": "fat32", "fat": "fat32", "fat16": "fat32", "linux-swap": "swap"}
    fs = aliases.get(fs, fs)
    if fs not in _DISK_FS_CHOICES:
        raise ValueError("fstype must be ext4, xfs, btrfs, fat32, exfat, ntfs, swap, or hfsplus")
    return fs


def _disk_label(raw: object, fs: str) -> str:
    label = str(raw or "BSAFE").strip() or "BSAFE"
    # Keep labels conservative across FAT/exFAT/NTFS/Linux tools.
    label = re.sub(r"[^A-Za-z0-9._ -]+", "_", label)[:32].strip() or "BSAFE"
    if fs == "fat32":
        label = label[:11]
    return label


def _tool_required(argv: list[str]) -> str | None:
    if argv and not shutil.which(argv[0]):
        return f"required tool not found: {argv[0]}"
    return None


def _mkfs_partition(part: str, fs: str, label: str) -> tuple[int, str, str]:
    spec = _DISK_FS_CHOICES[fs]
    argv = [str(x).replace("{part}", part).replace("{label}", label) for x in spec["mkfs"]]
    missing = _tool_required(argv)
    if missing:
        return 127, "", missing
    return run_system_argv(argv, 900)


def _all_partitions_unmounted_for_disk(disk: str) -> None:
    mounts = _lsblk_collect_mounts_by_node()
    for node, mps in mounts.items():
        if _base_disk_for_partition(node) == disk and mps:
            raise ValueError(f"cannot modify disk while {node} is mounted ({', '.join(mps)})")


def _part_path_after_create(disk: str, before: set[str]) -> str | None:
    deadline = time.monotonic() + 8.0
    while time.monotonic() < deadline:
        code, out, _ = run_system_argv(["lsblk", "-J", "-o", "PATH,NAME,TYPE", disk], 15)
        if code == 0 and out.strip():
            try:
                data = json.loads(out)
            except json.JSONDecodeError:
                data = {}
            parts: list[str] = []
            for dev in data.get("blockdevices") or []:
                for ch in dev.get("children") or []:
                    if (ch.get("type") or "").lower() == "part":
                        p = ch.get("path") or ("/dev/" + str(ch.get("name") or ""))
                        rp = _part_realpath_ok(str(p))
                        if rp:
                            parts.append(rp)
            created = [p for p in parts if p not in before]
            if created:
                created.sort()
                return created[-1]
        time.sleep(0.4)
    return None


def disk_apply_linux(body: dict) -> dict:
    op = str(body.get("op") or "").strip().lower()
    phrase = str(body.get("confirmPhrase") or "").strip()

    if op == "delete_partition":
        disk = _disk_realpath_ok(str(body.get("disk") or ""))
        if not disk:
            raise ValueError("invalid disk path")
        num = _body_int_nonbool(body.get("number"), "number")
        if num < 1:
            raise ValueError("number must be a positive integer partition slot")
        if phrase != f"DELETE {num} {disk}":
            raise ValueError("confirmPhrase must match the exact text shown in the UI")
        sj, _ = _sfdisk_json(disk)
        if not sj:
            raise ValueError("could not read partition table (sfdisk)")
        pt = sj.get("partitiontable")
        if not isinstance(pt, dict):
            raise ValueError("invalid partition table")
        mounts = _lsblk_collect_mounts_by_node()
        target_node: str | None = None
        for p in pt.get("partitions") or []:
            if not isinstance(p, dict):
                continue
            node = p.get("node")
            if not isinstance(node, str):
                continue
            pn = _partition_number_for_node(node)
            if pn == num:
                target_node = node
                break
        if not target_node:
            raise ValueError("partition number not found on this disk")
        tpath = _part_realpath_ok(target_node)
        if not tpath:
            raise ValueError("invalid partition device")
        mps = mounts.get(tpath, [])
        if mps:
            raise ValueError("cannot delete a mounted partition; unmount it first")
        code, out, err = run_system_argv(["parted", "-s", disk, "rm", str(num)], 120)
        return {"ok": code == 0, "code": code, "stdout": out, "stderr": err}

    if op == "create_partition":
        disk = _disk_realpath_ok(str(body.get("disk") or ""))
        if not disk:
            raise ValueError("invalid disk path")
        st = _body_int_nonbool(body.get("startSector"), "startSector")
        en = _body_int_nonbool(body.get("endSector"), "endSector")
        if en <= st:
            raise ValueError("startSector and endSector must satisfy end > start")
        fst = _disk_fs_choice(body.get("fstype") or "ext4")
        label = _disk_label(body.get("label"), fst)
        do_format = bool(body.get("format", True))
        if phrase != f"CREATE {disk}":
            raise ValueError("confirmPhrase must match CREATE <disk>")
        sj, _ = _sfdisk_json(disk)
        if not sj:
            raise ValueError("could not read partition table")
        pt = sj.get("partitiontable")
        if not isinstance(pt, dict):
            raise ValueError("invalid partition table")
        if _disk_hosts_live_recovery_session(disk):
            raise ValueError("cannot create partitions on a disk that hosts this recovery session")
        gaps = _free_gaps_sectors(pt)
        ok_gap = any(g["startSector"] <= st and en <= g["endSector"] for g in gaps)
        if not ok_gap:
            raise ValueError("requested range is not inside a single free region")
        before = set()
        code_b, out_b, _ = run_system_argv(["lsblk", "-J", "-o", "PATH,NAME,TYPE", disk], 15)
        if code_b == 0 and out_b.strip():
            try:
                data_b = json.loads(out_b)
                for dev in data_b.get("blockdevices") or []:
                    for ch in dev.get("children") or []:
                        if (ch.get("type") or "").lower() == "part":
                            p = ch.get("path") or ("/dev/" + str(ch.get("name") or ""))
                            rp = _part_realpath_ok(str(p))
                            if rp:
                                before.add(rp)
            except json.JSONDecodeError:
                pass
        part_fs = str(_DISK_FS_CHOICES[fst]["parted"])
        code, out, err = run_system_argv(
            [
                "parted",
                "-s",
                disk,
                "mkpart",
                "bsafe",
                part_fs,
                f"{st}s",
                f"{en}s",
            ],
            300,
        )
        run_system_argv(["partprobe", disk], 60)
        if code != 0:
            return {"ok": False, "code": code, "stdout": out, "stderr": err}
        new_part = _part_path_after_create(disk, before)
        if do_format and new_part:
            code2, out2, err2 = _mkfs_partition(new_part, fst, label)
            return {
                "ok": code2 == 0,
                "code": code2,
                "stdout": (out or "") + (out2 or ""),
                "stderr": (err or "") + (err2 or ""),
                "partition": new_part,
            }
        return {"ok": True, "code": code, "stdout": out, "stderr": err, "partition": new_part or ""}

    if op == "format_partition":
        part = _part_realpath_ok(str(body.get("partition") or ""))
        if not part:
            raise ValueError("invalid partition path")
        fst = _disk_fs_choice(body.get("fstype") or "ext4")
        label = _disk_label(body.get("label"), fst)
        if phrase != part:
            raise ValueError("confirmPhrase must exactly equal the partition device path")
        mounts = _lsblk_collect_mounts_by_node()
        mps = mounts.get(part, [])
        if mps:
            raise ValueError("cannot format a mounted partition")
        code, out, err = _mkfs_partition(part, fst, label)
        return {"ok": code == 0, "code": code, "stdout": out, "stderr": err}

    if op == "check_partition":
        part = _part_realpath_ok(str(body.get("partition") or ""))
        if not part:
            raise ValueError("invalid partition path")
        mounts = _lsblk_collect_mounts_by_node()
        if mounts.get(part):
            raise ValueError("run check on an unmounted partition")
        code_id, id_out, id_err = run_system_argv(["blkid", "-o", "value", "-s", "TYPE", part], 30)
        fs = (id_out or "").strip().lower()
        lines: list[str] = []
        if code_id == 0 and fs:
            lines.append(f"blkid TYPE={fs}")
        if fs.startswith("ext"):
            code, out, err = run_system_argv(["e2fsck", "-n", "-f", part], 600)
            lines.append(out or err)
            return {"ok": code in (0, 1, 2), "code": code, "stdout": "\n".join(lines), "stderr": err}
        if fs == "xfs":
            code, out, err = run_system_argv(["xfs_repair", "-n", part], 600)
            lines.append(out or err)
            return {"ok": code == 0, "code": code, "stdout": "\n".join(lines), "stderr": err}
        if fs == "btrfs":
            code, out, err = run_system_argv(["btrfs", "check", "--readonly", part], 600)
            lines.append(out or err)
            return {"ok": code == 0, "code": code, "stdout": "\n".join(lines), "stderr": err}
        if fs in ("vfat", "msdos", "fat", "fat32"):
            code, out, err = run_system_argv(["fsck.vfat", "-n", part], 600)
            lines.append(out or err)
            return {"ok": code in (0, 1), "code": code, "stdout": "\n".join(lines), "stderr": err}
        if fs == "exfat":
            code, out, err = run_system_argv(["fsck.exfat", "-n", part], 600)
            lines.append(out or err)
            return {"ok": code in (0, 1), "code": code, "stdout": "\n".join(lines), "stderr": err}
        if fs in ("hfsplus", "hfs+"):
            code, out, err = run_system_argv(["fsck.hfsplus", "-n", part], 600)
            lines.append(out or err)
            return {"ok": code == 0, "code": code, "stdout": "\n".join(lines), "stderr": err}
        if fs in ("ntfs", "fuseblk"):
            code, out, err = run_system_argv(["ntfsfix", "-n", part], 120)
            lines.append(out or err)
            return {"ok": code == 0, "code": code, "stdout": "\n".join(lines), "stderr": err}
        return {
            "ok": False,
            "code": 1,
            "stdout": "\n".join(lines) if lines else "",
            "stderr": (id_out or id_err or "").strip()
            or "blkid did not report a supported filesystem type for this partition",
        }

    if op == "init_table":
        disk = _disk_realpath_ok(str(body.get("disk") or ""))
        if not disk:
            raise ValueError("invalid disk path")
        style = str(body.get("style") or "").strip().lower()
        if style not in ("gpt", "msdos"):
            raise ValueError("style must be gpt or msdos")
        if phrase != f"INIT {disk}":
            raise ValueError("confirmPhrase must match INIT <disk>")
        if _disk_hosts_live_recovery_session(disk):
            raise ValueError("cannot initialize a disk that hosts this recovery session")
        code, out, err = run_system_argv(["parted", "-s", disk, "mklabel", style], 120)
        run_system_argv(["partprobe", disk], 60)
        return {"ok": code == 0, "code": code, "stdout": out, "stderr": err}

    if op == "wipe_disk":
        disk = _disk_realpath_ok(str(body.get("disk") or ""))
        if not disk:
            raise ValueError("invalid disk path")
        mode = str(body.get("mode") or "quick").strip().lower()
        if mode not in ("quick", "full"):
            raise ValueError("mode must be quick or full")
        if phrase != f"WIPE {disk}":
            raise ValueError("confirmPhrase must match WIPE <disk>")
        if _disk_hosts_live_recovery_session(disk):
            raise ValueError("cannot wipe a disk that hosts this recovery session")
        _all_partitions_unmounted_for_disk(disk)
        if mode == "full":
            code, out, err = run_system_argv(["wipefs", "-a", disk], 120)
            code2, out2, err2 = run_system_argv(["dd", "if=/dev/zero", f"of={disk}", "bs=16M", "conv=fsync"], 86400)
            run_system_argv(["partprobe", disk], 60)
            return {
                "ok": code == 0 and code2 == 0,
                "code": code2 if code2 != 0 else code,
                "stdout": (out or "") + (out2 or ""),
                "stderr": (err or "") + (err2 or ""),
            }
        size = 0
        try:
            size = int((run_system_argv(["blockdev", "--getsize64", disk], 15)[1] or "0").strip())
        except (TypeError, ValueError):
            size = 0
        code, out, err = run_system_argv(["wipefs", "-a", disk], 120)
        writes: list[tuple[int, str, str]] = []
        writes.append(run_system_argv(["dd", "if=/dev/zero", f"of={disk}", "bs=1M", "count=16", "conv=fsync"], 120))
        if size > 32 * 1024 * 1024:
            seek_mib = max(0, size // (1024 * 1024) - 16)
            writes.append(run_system_argv(["dd", "if=/dev/zero", f"of={disk}", "bs=1M", "count=16", f"seek={seek_mib}", "conv=fsync"], 120))
        run_system_argv(["partprobe", disk], 60)
        ok = code == 0 and all(w[0] == 0 for w in writes)
        return {
            "ok": ok,
            "code": 0 if ok else 1,
            "stdout": (out or "") + "".join(w[1] or "" for w in writes),
            "stderr": (err or "") + "".join(w[2] or "" for w in writes),
        }

    if op == "resize_partition":
        disk = _disk_realpath_ok(str(body.get("disk") or ""))
        if not disk:
            raise ValueError("invalid disk path")
        num = _body_int_nonbool(body.get("number"), "number")
        end_sector = _body_int_nonbool(body.get("endSector"), "endSector")
        if num < 1 or end_sector <= 0:
            raise ValueError("invalid partition number or end sector")
        if phrase != f"RESIZE {num} {disk}":
            raise ValueError("confirmPhrase must match RESIZE <number> <disk>")
        if _disk_hosts_live_recovery_session(disk):
            raise ValueError("cannot resize partitions on a disk that hosts this recovery session")
        _all_partitions_unmounted_for_disk(disk)
        code, out, err = run_system_argv(["parted", "-s", disk, "resizepart", str(num), f"{end_sector}s"], 300)
        run_system_argv(["partprobe", disk], 60)
        return {"ok": code == 0, "code": code, "stdout": out, "stderr": err}

    if op == "set_partition_name":
        disk = _disk_realpath_ok(str(body.get("disk") or ""))
        if not disk:
            raise ValueError("invalid disk path")
        num = _body_int_nonbool(body.get("number"), "number")
        name = _disk_label(body.get("name"), "ext4")
        if phrase != f"NAME {num} {disk}":
            raise ValueError("confirmPhrase must match NAME <number> <disk>")
        code, out, err = run_system_argv(["parted", "-s", disk, "name", str(num), name], 120)
        return {"ok": code == 0, "code": code, "stdout": out, "stderr": err}

    if op == "set_partition_flag":
        disk = _disk_realpath_ok(str(body.get("disk") or ""))
        if not disk:
            raise ValueError("invalid disk path")
        num = _body_int_nonbool(body.get("number"), "number")
        flag = str(body.get("flag") or "").strip().lower()
        state = str(body.get("state") or "on").strip().lower()
        if flag not in ("boot", "esp", "msftdata", "bios_grub", "lvm", "raid", "swap"):
            raise ValueError("unsupported partition flag")
        if state not in ("on", "off"):
            raise ValueError("state must be on or off")
        if phrase != f"FLAG {num} {disk}":
            raise ValueError("confirmPhrase must match FLAG <number> <disk>")
        code, out, err = run_system_argv(["parted", "-s", disk, "set", str(num), flag, state], 120)
        return {"ok": code == 0, "code": code, "stdout": out, "stderr": err}

    raise ValueError(f"unknown disk op: {op}")


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt: str, *args) -> None:
        return

    def _send(self, code: int, body: bytes, ctype: str) -> None:
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self._send_common_security_headers(ctype)
        self.end_headers()
        self.wfile.write(body)

    def _send_common_security_headers(self, ctype: str) -> None:
        ctype_l = (ctype or "").lower()
        is_html = "text/html" in ctype_l
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        if is_html:
            # Keep inline style/script support for bundled kiosk pages while
            # disallowing external sources and framing.
            self.send_header(
                "Content-Security-Policy",
                "default-src 'self'; "
                "base-uri 'none'; "
                "frame-ancestors 'none'; "
                "form-action 'self'; "
                "connect-src 'self'; "
                "img-src 'self' data:; "
                "style-src 'self' 'unsafe-inline'; "
                "script-src 'self' 'unsafe-inline'",
            )

    def _json(self, code: int, obj: dict) -> None:
        b = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self._send(code, b, "application/json; charset=utf-8")

    @staticmethod
    def _drain_request_body(rfile, nbytes: int) -> None:
        left = max(0, nbytes)
        while left > 0:
            chunk = rfile.read(min(65536, left))
            if not chunk:
                break
            left -= len(chunk)

    def _recovery_post_token_accepted(self) -> bool:
        if not RECOVERY_WEB_SECRET:
            return True
        got = (self.headers.get("X-BSAFE-Recovery-Token") or "").strip()
        return _recovery_tokens_equal(RECOVERY_WEB_SECRET, got)

    def _start_chunked(self, ctype: str) -> None:
        """Send a 200 with Transfer-Encoding: chunked. Caller must follow with
        _send_chunk(...) calls and finish with _end_chunked()."""
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Transfer-Encoding", "chunked")
        self._send_common_security_headers(ctype)
        self.send_header("X-Accel-Buffering", "no")
        self.end_headers()

    def _send_chunk(self, payload: bytes) -> bool:
        if not payload:
            return True
        try:
            self.wfile.write(f"{len(payload):X}\r\n".encode("ascii"))
            self.wfile.write(payload)
            self.wfile.write(b"\r\n")
            self.wfile.flush()
            return True
        except (BrokenPipeError, ConnectionResetError, OSError):
            return False

    def _end_chunked(self) -> None:
        try:
            self.wfile.write(b"0\r\n\r\n")
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, OSError):
            pass

    def _ndjson_chunk(self, obj: dict) -> bytes:
        return (json.dumps(obj, ensure_ascii=False) + "\n").encode("utf-8")

    def _handle_run_stream(self, body: dict) -> None:
        """Audit W4.18: stream subprocess output as NDJSON over chunked HTTP.

        Wire format (one JSON object per chunk, each separated by '\\n'):
          {"event":"start","argv":[...redacted...]}
          {"event":"line","stream":"stdout","text":"..."}
          ... repeated ...
          {"event":"done","ok":bool,"code":int}

        Recovery actions are still mutually exclusive (_recovery_lock) so a
        streaming restore cannot race a non-streaming verify.
        """
        op = body.get("op")
        if not op:
            self._json(400, {"ok": False, "error": "missing op"})
            return
        try:
            argv = build_argv(str(op), body.get("params") or {})
        except ValueError as e:
            self._json(400, {"ok": False, "error": str(e)})
            return
        if not os.path.isfile(BSAFE_BIN) or not os.access(BSAFE_BIN, os.X_OK):
            self._json(500, {"ok": False, "error": f"missing executable: {BSAFE_BIN}"})
            return

        if not _recovery_lock.acquire(blocking=False):
            self._json(409, {"ok": False, "error": "another recovery action is already running"})
            return

        proc = None
        try:
            self._start_chunked("application/x-ndjson; charset=utf-8")
            self._send_chunk(self._ndjson_chunk({"event": "start", "argv": redact_argv_for_ui(argv)}))
            proc = spawn_recovery_streaming(argv)
            assert proc.stdout is not None
            client_alive = True
            for line in proc.stdout:
                stripped = line.rstrip("\r\n")
                if not client_alive:
                    continue
                client_alive = self._send_chunk(self._ndjson_chunk({"event": "line", "stream": "stdout", "text": stripped}))
            code = proc.wait()
            if client_alive:
                self._send_chunk(self._ndjson_chunk({"event": "done", "ok": code == 0, "code": code}))
            self._end_chunked()
        except (BrokenPipeError, ConnectionResetError, OSError):
            if proc is not None and proc.poll() is None:
                try:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                except OSError:
                    pass
        finally:
            _recovery_lock.release()

    def _handle_cli_stream(self, body: dict) -> None:
        """Free-form ``bsafe-recovery`` console for the recovery web UI.

        The Linux recovery image disables Alt+F1 (Openbox swallows the keybind
        so users cannot escape the kiosk) so operators have no other way to run
        ad-hoc CLI flags the structured Recover tab does not expose. This
        endpoint accepts a typed command, validates it is a ``bsafe-recovery``
        invocation, and streams stdout/stderr back as NDJSON so the operator
        sees output as the child writes it. The same ``_recovery_lock`` as the
        other run endpoints serialises this against structured ops.
        """
        try:
            argv = parse_cli_command(str(body.get("command") or ""))
        except ValueError as e:
            self._json(400, {"ok": False, "error": str(e)})
            return

        if not os.path.isfile(BSAFE_BIN) or not os.access(BSAFE_BIN, os.X_OK):
            self._json(500, {"ok": False, "error": f"missing executable: {BSAFE_BIN}"})
            return

        if not _recovery_lock.acquire(blocking=False):
            self._json(409, {"ok": False, "error": "another recovery action is already running"})
            return

        proc = None
        try:
            self._start_chunked("application/x-ndjson; charset=utf-8")
            # Display "bsafe-recovery ..." to the operator (with the validated
            # binary path collapsed back to the program basename) so the
            # echoed command line matches what they typed.
            display_argv = ["bsafe-recovery"] + argv[1:]
            self._send_chunk(self._ndjson_chunk({"event": "start", "argv": redact_argv_for_ui(display_argv)}))
            proc = spawn_recovery_streaming(argv)
            assert proc.stdout is not None
            client_alive = True
            for line in proc.stdout:
                stripped = line.rstrip("\r\n")
                if not client_alive:
                    continue
                client_alive = self._send_chunk(
                    self._ndjson_chunk({"event": "line", "stream": "stdout", "text": stripped})
                )
            code = proc.wait()
            if client_alive:
                self._send_chunk(self._ndjson_chunk({"event": "done", "ok": code == 0, "code": code}))
            self._end_chunked()
        except (BrokenPipeError, ConnectionResetError, OSError):
            if proc is not None and proc.poll() is None:
                try:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                except OSError:
                    pass
        finally:
            _recovery_lock.release()

    def do_GET(self) -> None:
        u = urlparse(self.path)
        path = unquote(u.path)
        qs = parse_qs(u.query)

        if path == "/api/health":
            self._json(
                200,
                {
                    "ok": True,
                    "capture_include_support": _capture_include_support_bundle({}),
                },
            )
            return

        if path == "/api/boot-status":
            lines: list[str] = []
            if BOOT_LOG_PATH.is_file():
                try:
                    raw = BOOT_LOG_PATH.read_text(encoding="utf-8", errors="replace")
                    lines = [ln.strip() for ln in raw.splitlines() if ln.strip()]
                except OSError:
                    lines = []
            boot_seconds = 0.0
            if BOOT_STARTED_PATH.is_file():
                try:
                    t0 = int(BOOT_STARTED_PATH.read_text(encoding="utf-8").strip() or "0")
                    if t0 > 0:
                        boot_seconds = max(0.0, time.time() - float(t0))
                except (OSError, ValueError):
                    boot_seconds = 0.0
            self._json(200, {"ok": True, "lines": lines[-32:], "boot_seconds": round(boot_seconds, 2)})
            return

        if path == "/api/v1/system/lsblk":
            code, out, err = run_system_argv(["lsblk", "-o", "NAME,SIZE,FSTYPE,MOUNTPOINTS,MODEL", "-J"], 60)
            self._json(200, {"ok": code == 0, "code": code, "stdout": out, "stderr": err})
            return

        if path == "/api/v1/disks/layout":
            try:
                self._json(200, disk_layout_linux())
            except Exception as e:
                self._json(200, {"ok": False, "backend": "linux", "disks": [], "error": f"disk_layout_linux crashed: {e}"})
            return

        if path == "/api/v1/system/drives":
            automount_usb_volumes()
            ltom, mtl = host_drive_maps()
            lsblk_full = [
                "lsblk",
                "-J",
                "-o",
                "NAME,SIZE,FSTYPE,MOUNTPOINTS,MODEL,TYPE,RM,HOTPLUG,PTTYPE,RO",
            ]
            lsblk_min = [
                "lsblk",
                "-J",
                "-o",
                "NAME,SIZE,FSTYPE,MOUNTPOINTS,MODEL,TYPE,RM",
            ]
            code, out, err = run_system_argv(lsblk_full, 60)
            if code != 0:
                code, out, err = run_system_argv(lsblk_min, 60)
            tree = None
            if code == 0 and out.strip():
                try:
                    tree = json.loads(out)
                    augment_lsblk_windows_familiar(tree)
                except json.JSONDecodeError:
                    tree = None
            self._json(
                200,
                {
                    "ok": code == 0,
                    "code": code,
                    "stderr": err,
                    "lsblk": tree,
                    "letters": {f"{k}:": v for k, v in ltom.items()},
                    "mountToLetter": mtl,
                },
            )
            return

        if path == "/api/v1/system/usb/automount":
            self._json(200, automount_usb_volumes())
            return

        if path == "/api/v1/browse/local":
            self._json(200, browse_local_dir(qs.get("path", [""])[0]))
            return

        if path == "/api/v1/browse/locations":
            self._json(200, browse_network_locations())
            return

        if path == "/api/v1/browse/sources":
            self._json(200, browse_sources())
            return

        if path == "/api/v1/recovery/backups":
            self._json(200, scan_backup_locations())
            return

        if path == "/api/v1/system/ip-addrs":
            code, out, err = run_system_argv(["ip", "-json", "addr"], 30)
            if code == 0 and out.strip().startswith("["):
                route_code, route_out, _route_err = run_system_argv(["ip", "-json", "route"], 30)
                gateways = parse_ip_json_gateways(route_out) if route_code == 0 else {}
                route6_code, route6_out, _route6_err = run_system_argv(["ip", "-json", "-6", "route"], 30)
                if route6_code == 0:
                    for dev, dev_gateways in parse_ip_json_gateways(route6_out).items():
                        gateways.setdefault(dev, [])
                        for gateway in dev_gateways:
                            if gateway not in gateways[dev]:
                                gateways[dev].append(gateway)
                rows = parse_ip_json_interfaces(out, gateways)
                self._json(200, {"ok": True, "format": "json", "interfaces": rows, "stderr": err})
                return
            code2, out2, err2 = run_system_argv(["ip", "-br", "a"], 30)
            self._json(
                200,
                {
                    "ok": code2 == 0,
                    "format": "text",
                    "stdout": out2 or err2,
                    "stderr": err2,
                },
            )
            return

        if path == "/api/v1/system/ip":
            code, out, err = run_system_argv(["ip", "-br", "a"], 30)
            self._json(200, {"ok": code == 0, "code": code, "stdout": out, "stderr": err})
            return

        if path == "/api/v1/system/journal":
            code, out, err = run_system_argv(["journalctl", "-b", "-n", "200", "--no-pager"], 60)
            self._json(200, {"ok": code == 0, "code": code, "stdout": out or err, "stderr": err})
            return

        if path == "/api/v1/system/wifi/networks":
            try:
                self._json(200, wifi_list_networks_api())
            except Exception as e:
                self._json(200, {"ok": False, "error": f"wifi scan crashed: {e}", "networks": [], "station": None})
            return

        if path == "/api/v1/system/wifi/status":
            try:
                self._json(200, wifi_status_api())
            except Exception as e:
                self._json(200, {"ok": False, "error": f"wifi status crashed: {e}", "station": None, "iwd_active": False})
            return

        if path == "/api/v1/system/wifi":
            code, out, err = run_system_argv(["/bin/sh", "/usr/local/sbin/bsafe-wifi-status"], 45)
            self._json(
                200,
                {"ok": code == 0, "code": code, "stdout": out or err, "stderr": err},
            )
            return

        if path == "/" or path == "/index.html":
            index = STATIC_DIR / "index.html"
            if not index.is_file():
                self._send(500, b"missing static", "text/plain; charset=utf-8")
                return
            self._send(200, index.read_bytes(), "text/html; charset=utf-8")
            return

        if path == "/boot-splash" or path == "/boot-splash.html":
            splash = STATIC_DIR / "boot-splash.html"
            if not splash.is_file():
                self._send(500, b"missing boot splash", "text/plain; charset=utf-8")
                return
            self._send(200, splash.read_bytes(), "text/html; charset=utf-8")
            return

        if path.startswith("/static/"):
            rel = path[len("/static/") :].lstrip("/")
            if ".." in rel or rel.startswith("/"):
                self._send(400, b"bad path", "text/plain; charset=utf-8")
                return
            f = (STATIC_DIR / rel).resolve()
            try:
                f.relative_to(STATIC_DIR.resolve())
            except ValueError:
                self._send(403, b"forbidden", "text/plain; charset=utf-8")
                return
            if not f.is_file():
                self._send(404, b"not found", "text/plain; charset=utf-8")
                return
            if f.suffix == ".css":
                ctype = "text/css; charset=utf-8"
            elif f.suffix == ".js":
                ctype = "application/javascript; charset=utf-8"
            elif f.suffix == ".png":
                ctype = "image/png"
            elif f.suffix in (".svg",):
                ctype = "image/svg+xml"
            else:
                ctype = "application/octet-stream"
            self._send(200, f.read_bytes(), ctype)
            return

        self._send(404, b"not found", "text/plain; charset=utf-8")

    def do_POST(self) -> None:
        u = urlparse(self.path)
        try:
            ln = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            ln = 0
        if ln < 0:
            ln = 0
        if ln > 2_000_000:
            self._drain_request_body(self.rfile, ln)
            self._json(413, {"ok": False, "error": "body too large"})
            return

        if RECOVERY_WEB_SECRET and not self._recovery_post_token_accepted():
            self._drain_request_body(self.rfile, ln)
            self._json(
                401,
                {
                    "ok": False,
                    "error": "Missing or invalid X-BSAFE-Recovery-Token "
                    "(must match BSAFE_RECOVERY_WEB_SECRET when that env var is set).",
                },
            )
            return

        raw = self.rfile.read(ln)
        try:
            body = json.loads(raw.decode("utf-8")) if raw else {}
        except json.JSONDecodeError:
            self._json(400, {"ok": False, "error": "invalid JSON"})
            return

        if u.path == "/api/v1/system/screenshot":
            self._json(200, save_screenshot_to_usb(body if isinstance(body, dict) else {}))
            return

        if u.path == "/api/v1/system/wifi/connect":
            self._json(200, wifi_connect_api(body if isinstance(body, dict) else {}))
            return

        if u.path == "/api/v1/system/wifi/connect-enterprise":
            self._json(200, wifi_connect_enterprise_api(body if isinstance(body, dict) else {}))
            return

        if u.path == "/api/v1/system/wifi/disconnect":
            self._json(200, wifi_disconnect_api())
            return

        if u.path == "/api/v1/system/smb/mount":
            self._json(200, smb_mount_api(body if isinstance(body, dict) else {}))
            return

        if u.path == "/api/v1/system/net-repo/mount":
            self._json(200, net_repo_mount_api(body if isinstance(body, dict) else {}))
            return

        if u.path == "/api/v1/disks/apply":
            if not isinstance(body, dict):
                self._json(400, {"ok": False, "error": "body must be a JSON object"})
                return
            try:
                with _recovery_lock:
                    result = disk_apply_linux(body)
            except ValueError as e:
                self._json(400, {"ok": False, "error": str(e)})
                return
            self._json(
                200,
                {
                    "ok": bool(result.get("ok")),
                    "code": result.get("code", -1),
                    "stdout": result.get("stdout", ""),
                    "stderr": result.get("stderr", ""),
                },
            )
            return

        if u.path == "/api/v1/run-stream":
            if not isinstance(body, dict):
                self._json(400, {"ok": False, "error": "body must be a JSON object"})
                return
            self._handle_run_stream(body)
            return

        if u.path == "/api/v1/cli-stream":
            if not isinstance(body, dict):
                self._json(400, {"ok": False, "error": "body must be a JSON object"})
                return
            self._handle_cli_stream(body)
            return

        if u.path != "/api/v1/run":
            self._send(404, b"not found", "text/plain; charset=utf-8")
            return

        if not isinstance(body, dict):
            self._json(400, {"ok": False, "error": "body must be a JSON object"})
            return

        op = body.get("op")
        if not op:
            self._json(400, {"ok": False, "error": "missing op"})
            return
        if op == "poweroff":
            # logind + polkit (see /etc/polkit-1/rules.d/99-bsafe-recovery.rules).
            subprocess.Popen(
                [
                    "busctl",
                    "--system",
                    "call",
                    "org.freedesktop.login1",
                    "/org/freedesktop/login1",
                    "org.freedesktop.login1.Manager",
                    "PowerOff",
                    "b",
                    "false",
                ]
            )
            self._json(200, {"ok": True, "stdout": "poweroff requested", "stderr": "", "code": 0})
            return
        if op == "reboot":
            subprocess.Popen(
                [
                    "busctl",
                    "--system",
                    "call",
                    "org.freedesktop.login1",
                    "/org/freedesktop/login1",
                    "org.freedesktop.login1.Manager",
                    "Reboot",
                    "b",
                    "false",
                ]
            )
            self._json(200, {"ok": True, "stdout": "reboot requested", "stderr": "", "code": 0})
            return

        try:
            argv = build_argv(str(op), body.get("params") or {})
        except ValueError as e:
            self._json(400, {"ok": False, "error": str(e)})
            return

        if not os.path.isfile(BSAFE_BIN) or not os.access(BSAFE_BIN, os.X_OK):
            self._json(500, {"ok": False, "error": f"missing executable: {BSAFE_BIN}"})
            return

        with _recovery_lock:
            code, out, err = run_recovery_argv(argv)

        self._json(
            200,
            {
                "ok": code == 0,
                "code": code,
                "stdout": out,
                "stderr": err,
                "argv": redact_argv_for_ui(argv),
            },
        )


def main() -> None:
    if not STATIC_DIR.is_dir():
        raise SystemExit(f"missing static dir: {STATIC_DIR}")

    if _listen_requires_recovery_secret(LISTEN) and not RECOVERY_WEB_SECRET:
        raise SystemExit(
            "BSAFE_RECOVERY_WEB_SECRET is required when BSAFE_RECOVERY_WEB_BIND is not loopback-only "
            f"(current bind: {LISTEN!r}). Use a long random value and send it on every POST to /api/* as "
            "header X-BSAFE-Recovery-Token."
        )

    if RECOVERY_WEB_SECRET and len(RECOVERY_WEB_SECRET) < 16:
        raise SystemExit("BSAFE_RECOVERY_WEB_SECRET must be at least 16 characters.")

    if _listen_requires_recovery_secret(LISTEN) and RECOVERY_WEB_SECRET:
        print(
            "bsafe-recovery-web SECURITY: listening on a non-loopback bind; GET /api/* is still reachable "
            "without the recovery token; restrict reach with firewall, VPN, or trusted LAN only.",
            flush=True,
        )

    if RECOVERY_WEB_SECRET:
        print(
            "bsafe-recovery-web: BSAFE_RECOVERY_WEB_SECRET is set; all POST requests to /api/* require "
            "header X-BSAFE-Recovery-Token matching that value.",
            flush=True,
        )

    httpd = ThreadingHTTPServer((LISTEN, PORT), Handler)
    httpd.daemon_threads = True
    print(
        "bsafe-recovery-web ready (bind "
        + repr(LISTEN)
        + f", port {PORT}; configure with BSAFE_RECOVERY_WEB_BIND / BSAFE_RECOVERY_WEB_PORT / BSAFE_RECOVERY_WEB_SECRET).",
        flush=True,
    )
    httpd.serve_forever()


if __name__ == "__main__":
    main()
