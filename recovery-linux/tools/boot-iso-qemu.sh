#!/usr/bin/env bash
# Boot a hybrid live .iso in QEMU (WSL2 or Linux). No CI modes — just starts a window.
#
#   bash recovery-linux/tools/boot-iso-qemu.sh /path/to/file.iso
#
# Optional extra args are passed to qemu (e.g. -display none -serial stdio).
set -euo pipefail

ISO="${1:?usage: $0 /path/to.iso [qemu-extra-args...]}"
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
exec "$Q" \
  -machine "q35,accel=$acc" -cpu "$cpu" -m 4096 -smp 2 \
  -cdrom "$ISO" -boot order=d,menu=on \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 \
  -vga "$VGA" \
  "$@"
