#!/usr/bin/env bash
set -euo pipefail

DIST_DIR="${1:-./dist}"
INITRAMFS="${DIST_DIR}/brianslinux-initramfs.cpio.gz"

if [ ! -f "${INITRAMFS}" ]; then
    echo "[ERROR] Missing ${INITRAMFS}. Run build_distro_iso.sh first."
    exit 1
fi

KERNEL_IMG="${BRIANSLINUX_KERNEL:-$(ls -1 /boot/vmlinuz-* 2>/dev/null | tail -n 1 || true)}"
if [ -z "${KERNEL_IMG}" ] || [ ! -r "${KERNEL_IMG}" ]; then
    echo "[ERROR] Readable Linux kernel image not found in /boot/vmlinuz-*. Install linux-image-virtual or set BRIANSLINUX_KERNEL."
    exit 1
fi

echo "[QEMU] Booting BriansLinux initramfs (${INITRAMFS}) with kernel ${KERNEL_IMG}..."
BOOT_LOG=$(timeout 30s qemu-system-x86_64 \
    -machine q35 \
    -cpu qemu64 \
    -smp 2 \
    -m 512M \
    -nographic \
    -no-reboot \
    -kernel "${KERNEL_IMG}" \
    -initrd "${INITRAMFS}" \
    -append "console=ttyS0 panic=-1 rdinit=/init" 2>&1 || true)

echo "${BOOT_LOG}"

if echo "${BOOT_LOG}" | grep -q "\[PASS\] brians-init (PID 1):"; then
    echo "[PASS] Live QEMU Linux kernel & brians-init PID 1 boot verified!"
    exit 0
else
    echo "[FAIL] Expected brians-init PID 1 serial output not observed."
    exit 1
fi
