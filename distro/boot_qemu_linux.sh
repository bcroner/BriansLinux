#!/usr/bin/env bash
# Boots BriansLinux in QEMU.
#
#   boot_qemu_linux.sh [OUT_DIR]            self-check over two boots with a data disk, then the
#                                           ISO under BIOS and UEFI; exit status says pass or fail
#   boot_qemu_linux.sh --shell [OUT_DIR]    interactive console (Ctrl-A X quits)
set -euo pipefail

shell=0
if [ "${1:-}" = --shell ]; then shell=1; shift; fi
out="$(realpath "${1:-./dist}")"
[ -f "$out/brianslinux-initramfs.cpio.gz" ] || { echo "error: no image in $out; run build_distro_iso.sh" >&2; exit 1; }

args=(-machine q35 -smp 2 -m 1G -display none -no-reboot -nic "user,model=virtio-net-pci")
if [ -w /dev/kvm ]; then args+=(-accel kvm -cpu host); else args+=(-accel tcg -cpu max); fi
direct=(-kernel "$out/vmlinuz" -initrd "$out/brianslinux-initramfs.cpio.gz")

if [ $shell = 1 ]; then
    exec qemu-system-x86_64 "${args[@]}" "${direct[@]}" -append "console=ttyS0 quiet" -serial mon:stdio
fi

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
truncate -s 64M "$work/data.img"
mke2fs -q -t ext4 -L BRIANS-DATA "$work/data.img"

boot() { # name, qemu arguments...
    local name=$1; shift
    echo "=== $name"
    timeout 400 qemu-system-x86_64 "${args[@]}" "$@" -serial stdio < /dev/null 2>&1 | tr -d '\r' | tee "$out/$name.log" || true
    grep -q '^BRIANS-VERIFY: OK$' "$out/$name.log" || { echo "[FAIL] $name"; exit 1; }
    # It must also have shut down by itself, cleanly.
    grep -q '^brians-init: goodbye$' "$out/$name.log" || { echo "[FAIL] $name: no clean shutdown"; exit 1; }
}
append="console=ttyS0 quiet panic=-1 brians.verify"
disk=(-drive "file=$work/data.img,format=raw,if=virtio")
boot first-boot "${direct[@]}" -append "$append" "${disk[@]}"
boot second-boot "${direct[@]}" -append "$append" "${disk[@]}"
grep -q '^=== second boot$' "$out/second-boot.log" || { echo "[FAIL] data didn't persist"; exit 1; }
e2fsck -fn "$work/data.img" >/dev/null || { echo "[FAIL] data disk wasn't unmounted cleanly"; exit 1; }
if [ -f "$out/brianslinux.iso" ]; then
    # The released ISO, unmodified: its boot menu recognises this product name.
    args+=(-smbios "type=1,product=brians-verify")
    boot iso-boot-bios -cdrom "$out/brianslinux.iso" -boot d
    ovmf=/usr/share/OVMF/OVMF_CODE_4M.fd
    if [ -f "$ovmf" ]; then
        cp /usr/share/OVMF/OVMF_VARS_4M.fd "$work/vars.fd"
        boot iso-boot-uefi -cdrom "$out/brianslinux.iso" -drive "if=pflash,format=raw,readonly=on,file=$ovmf" \
            -drive "if=pflash,format=raw,file=$work/vars.fd"
    else
        echo "=== iso-boot-uefi skipped: ovmf isn't installed"
    fi
fi
echo "[PASS] BriansLinux booted, checked itself and shut down cleanly every time"
