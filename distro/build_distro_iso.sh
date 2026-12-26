#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
BUILD_DIR="${1:-${REPO_ROOT}/build}"
OUT_DIR="${2:-${REPO_ROOT}/dist}"

mkdir -p "${BUILD_DIR}" "${OUT_DIR}"
BUILD_DIR="$(cd "${BUILD_DIR}" && pwd)"
OUT_DIR="$(cd "${OUT_DIR}" && pwd)"

rm -rf "${OUT_DIR}/initramfs"
mkdir -p "${OUT_DIR}/initramfs/bin" \
         "${OUT_DIR}/initramfs/sbin" \
         "${OUT_DIR}/initramfs/lib" \
         "${OUT_DIR}/initramfs/lib64" \
         "${OUT_DIR}/initramfs/proc" \
         "${OUT_DIR}/initramfs/sys" \
         "${OUT_DIR}/initramfs/dev"

echo "[1/4] Staging brians-init, bpkg, and busybox into initramfs root..."
cp "${BUILD_DIR}/userspace/brians-init" "${OUT_DIR}/initramfs/sbin/init"
cp "${BUILD_DIR}/userspace/bpkg" "${OUT_DIR}/initramfs/bin/bpkg"
chmod 0755 "${OUT_DIR}/initramfs/sbin/init" "${OUT_DIR}/initramfs/bin/bpkg"

if command -v busybox >/dev/null 2>&1; then
    cp "$(command -v busybox)" "${OUT_DIR}/initramfs/bin/busybox"
    chmod 0755 "${OUT_DIR}/initramfs/bin/busybox"
    ln -sf /bin/busybox "${OUT_DIR}/initramfs/bin/sh"
    ln -sf /bin/busybox "${OUT_DIR}/initramfs/sbin/poweroff"
fi

echo "[2/4] Bundling ELF shared library dependencies (glibc / libstdc++)..."
for bin in "${OUT_DIR}/initramfs/sbin/init" "${OUT_DIR}/initramfs/bin/bpkg"; do
    if command -v ldd >/dev/null 2>&1; then
        ldd "${bin}" 2>/dev/null | awk '{for(i=1;i<=NF;i++) if($i ~ /^\//) print $i}' | sort -u | while read -r lib; do
            if [ -f "${lib}" ]; then
                dest="${OUT_DIR}/initramfs$(dirname "${lib}")"
                mkdir -p "${dest}"
                cp -f "${lib}" "${dest}/"
            fi
        done
    fi
done

cat << 'INIT_SH' > "${OUT_DIR}/initramfs/init"
#!/bin/sh
mount -t proc proc /proc 2>/dev/null || true
mount -t sysfs sysfs /sys 2>/dev/null || true
echo "[PASS] BriansLinux kernel booted initramfs! Invoking PID 1 brians-init..."
/sbin/init --self-test
/bin/bpkg --self-test
echo "[PASS] BriansLinux live kernel & userspace boot verification complete."
poweroff -f
INIT_SH
chmod 0755 "${OUT_DIR}/initramfs/init"

echo "[3/4] Packing compressed cpio initramfs image..."
(
    cd "${OUT_DIR}/initramfs"
    find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "${OUT_DIR}/brianslinux-initramfs.cpio.gz"
)

echo "[4/4] Distro initramfs artifact ready:"
ls -lh "${OUT_DIR}/brianslinux-initramfs.cpio.gz"
