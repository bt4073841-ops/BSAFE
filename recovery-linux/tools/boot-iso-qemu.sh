#!/usr/bin/env bash
# Boot a hybrid live .iso in QEMU (WSL2 or Linux). No CI modes — just starts a window.
#
#   bash recovery-linux/tools/boot-iso-qemu.sh /path/to/file.iso
#   bash recovery-linux/tools/boot-iso-qemu.sh --safe-graphics /path/to/file.iso
#
# Optional extra args are passed to qemu (e.g. -display none -serial stdio).
set -euo pipefail

SAFE_GRAPHICS=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --safe-graphics)
      SAFE_GRAPHICS=1
      shift
      ;;
    -h|--help)
      echo "usage: $0 [--safe-graphics] /path/to.iso [qemu-extra-args...]"
      exit 0
      ;;
    --)
      shift
      break
      ;;
    *)
      break
      ;;
  esac
done

ISO="${1:?usage: $0 [--safe-graphics] /path/to.iso [qemu-extra-args...]}"
shift || true
while [[ "${1:-}" == "--" ]]; do shift; done
ISO=$(readlink -f "$ISO")
[[ -f "$ISO" ]] || { echo "not a file: $ISO" >&2; exit 1; }

Q=qemu-system-x86_64
have() { command -v "$1" >/dev/null 2>&1; }
have "$Q" || { echo "install: sudo apt install qemu-system-x86" >&2; exit 1; }

acc=tcg cpu=max
if [[ $(uname -s) == Linux && -r /dev/kvm && -w /dev/kvm ]]; then
  acc=kvm cpu=host
fi

echo "== QEMU: $ISO (accel=$acc) =="
# std VGA is more forgiving than virtio for firmware and early KMS in minimal guests; override with e.g. BSAFE_QEMU_VGA=virtio
VGA="${BSAFE_QEMU_VGA:-std}"
echo "== VGA: $VGA (set BSAFE_QEMU_VGA=virtio to force virtio) =="
if [[ "$acc" != "kvm" ]]; then
  echo "== NOTE: running without KVM (TCG). Boot can look frozen/black for a while under emulation =="
fi
if [[ "$SAFE_GRAPHICS" = "1" ]]; then
  cat <<'EOF'
== SAFE GRAPHICS GUIDE ==
If boot still goes black:
  BIOS/isolinux: highlight "Live", press Tab, append: nomodeset
  UEFI/GRUB:     press e, append: nomodeset, then boot with Ctrl+X/F10

For repeatable tests, rebuild with (defaults already include nomodeset):
  export BSAFE_LAPTOP_COMPAT=1
  export BSAFE_LIVE_BOOT_VERBOSE=1
EOF
fi
exec "$Q" \
  -machine "q35,accel=$acc" -cpu "$cpu" -m 4096 -smp 2 \
  -cdrom "$ISO" -boot order=d,menu=on \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 \
  -vga "$VGA" \
  -display gtk,gl=off \
  "$@"
