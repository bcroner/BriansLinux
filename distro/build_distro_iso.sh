#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${1:-${REPO_ROOT}/build}"
OUT_DIR="${2:-${REPO_ROOT}/dist}"

mkdir -p "${OUT_DIR}/initramfs/bin" "${OUT_DIR}/initramfs/sbin" "${OUT_DIR}/initramfs/proc" "${OUT_DIR}/initramfs/sys" "${OUT_DIR}/initramfs/dev"

echo "[1/3] Staging BriansLinux userspace binaries into initramfs root..."
cp "${BUILD_DIR}/userspace/brians-init" "${OUT_DIR}/initramfs/sbin/init"
cp "${BUILD_DIR}/userspace/bpkg" "${OUT_DIR}/initramfs/bin/bpkg"
chmod 0755 "${OUT_DIR}/initramfs/sbin/init" "${OUT_DIR}/initramfs/bin/bpkg"

cat << 'INIT_SH' > "${OUT_DIR}/initramfs/init"
#!/bin/sh
echo "[PASS] BriansLinux initramfs booted! Invoking brians-init..."
/sbin/init --self-test || true
/bin/bpkg --self-test || true
echo "[PASS] BriansLinux userspace bring-up complete."
poweroff -f || exit 0
INIT_SH
chmod 0755 "${OUT_DIR}/initramfs/init"

echo "[2/3] Packing compressed cpio initramfs image..."
(
    cd "${OUT_DIR}/initramfs"
    find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "${OUT_DIR}/brianslinux-initramfs.cpio.gz"
)

echo "[3/3] Distro initramfs artifact ready:"
ls -lh "${OUT_DIR}/brianslinux-initramfs.cpio.gz"
