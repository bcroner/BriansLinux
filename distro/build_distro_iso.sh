#!/usr/bin/env bash
# Builds a bootable BriansLinux image.
#
#   build_distro_iso.sh [BUILD_DIR] [OUT_DIR]
#
#   BRIANSLINUX_KERNEL   kernel image       (default: newest /boot/vmlinuz-*)
#   BRIANSLINUX_MODULES  its module tree    (default: /lib/modules/<version of that kernel>)
#   BRIANSLINUX_DRIVERS  modules to include for hardware the machine may have; they are
#                        loaded only if it does (default: common network, input, display)
#   BRIANSLINUX_DESKTOP=1  add this machine's Weston, udev and fonts: a graphical image
#   BRIANSLINUX_ISO=0    only make the initramfs
#
# Needs in the source tree: `make -C kernel` done for that kernel. Output:
#   OUT_DIR/brianslinux-initramfs.cpio.gz, OUT_DIR/vmlinuz, OUT_DIR/brianslinux.iso
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="$(realpath "${1:-$repo/build}")"
mkdir -p "${2:-$repo/dist}"
out="$(realpath "${2:-$repo/dist}")"
die() { echo "error: $*" >&2; exit 1; }

kernel="${BRIANSLINUX_KERNEL:-$(find /boot -maxdepth 1 -name 'vmlinuz-*' 2>/dev/null | sort -V | tail -n1)}"
[ -r "$kernel" ] || die "no readable kernel image; install one or set BRIANSLINUX_KERNEL"
kver="${kernel##*/vmlinuz-}"
modules="${BRIANSLINUX_MODULES:-/lib/modules/$kver}"
ko="$repo/kernel/drivers/brians_zero_io.ko"
bpf="$repo/kernel/sched_ext/sched_brians.bpf.o"
for f in "$ko" "$bpf"; do [ -f "$f" ] || die "missing $f; run make -C kernel"; done
[ "$(modinfo -F vermagic "$ko" | cut -d' ' -f1)" = "$kver" ] ||
    die "brians_zero_io.ko was built for $(modinfo -F vermagic "$ko" | cut -d' ' -f1), not $kver"
for t in cpio gzip zstd modprobe depmod modinfo cmake; do command -v "$t" >/dev/null || die "$t is not installed"; done
busybox="$(command -v busybox)" || die "busybox-static is not installed"
! ldd "$busybox" >/dev/null 2>&1 || die "$busybox is not static; install busybox-static"

root="$out/initramfs"
rm -rf "$root"
echo "[1/4] Root filesystem"
mkdir -p "$root"/{proc,sys,dev,run,tmp,root,mnt,var/lib,etc,usr/{bin,sbin,lib}}
ln -s usr/bin "$root/bin"
ln -s usr/sbin "$root/sbin"
ln -s usr/lib "$root/lib"
ln -s usr/lib64 "$root/lib64"
mkdir -p "$root/usr/lib64"
cp -R "$repo/distro/rootfs/." "$root/"
install -m 755 "$busybox" "$root/usr/bin/busybox"
"$busybox" --list | while read -r a; do
    # init is ours; the applets that would shut down behind brians-init's back signal it instead
    case $a in busybox|init|linuxrc) ;; *) ln -s busybox "$root/usr/bin/$a" ;; esac
done
DESTDIR="$out/stage" cmake --install "$build" --prefix /usr --strip >/dev/null
cp -R "$out/stage/usr/." "$root/usr/"
rm -rf "$out/stage"
ln -s usr/sbin/brians-init "$root/init"
install -m 644 "$bpf" "$root/usr/lib/brianslinux/"

echo "[2/4] Kernel modules for $kver"
mdir="$root/usr/lib/modules/$kver"
mkdir -p "$mdir/extra"
cp "$ko" "$mdir/extra/"
drivers="${BRIANSLINUX_DRIVERS-virtio_net virtio_gpu virtio_input bochs usbhid hid_generic e1000 e1000e igb igc r8169}"
for m in $drivers; do
    list="$(modprobe -d "${modules%/lib/modules/*}/" -S "$kver" --show-depends "$m" 2>/dev/null)" ||
        { echo "      $m: not in this kernel's module tree, left out"; continue; }
    awk '$1 == "insmod" {print $2}' <<< "$list" |
        while read -r f; do
            case $f in
            *.zst) zstd -dqf "$f" -o "$mdir/extra/$(basename "${f%.zst}")" ;;
            *) cp "$f" "$mdir/extra/" ;;
            esac
        done
done
depmod -b "$root/usr" "$kver" 2>/dev/null || depmod -b "$root" "$kver"

if [ "${BRIANSLINUX_DESKTOP:-0}" = 1 ]; then
    echo "      Desktop: $(weston --version)"
    lib="$(dirname "$(find /usr/lib -name 'libweston-*.so.0' | head -n1)")"
    # These are loaded by path at run time. The GL renderer would drag in all of Mesa;
    # session.conf uses the software one.
    files=(/usr/bin/weston /usr/bin/weston-terminal /usr/bin/udevadm /usr/libexec/weston-desktop-shell
        /usr/libexec/weston-keyboard /usr/lib/systemd/systemd-udevd /usr/lib/udev /usr/share/weston
        /usr/share/X11/xkb /usr/share/libinput /usr/share/fonts/truetype/dejavu /etc/fonts "$lib/weston"
        "$(find "$lib" -maxdepth 1 -type d -name 'libweston-*')")
    for f in "${files[@]}"; do
        [ -e "$f" ] || die "BRIANSLINUX_DESKTOP=1 needs $f (packages: weston udev xkb-data fonts-dejavu-core fonts-dejavu-mono)"
        mkdir -p "$root$(dirname "$f")"
        cp -a "$f" "$root$(dirname "$f")/"
    done
    rm -rf "$root"/usr/lib/*/libweston-*/{gl-renderer,x11-backend,wayland-backend,rdp-backend,vnc-backend}.so \
        "$root"/usr/lib/*/libweston-*/{pipewire-plugin,remoting-plugin,xwayland}.so "$root/usr/lib/udev/hwdb.d"
fi

echo "[3/4] Shared libraries and initramfs"
find "$root/usr" -type f \( -perm -u+x -o -name '*.so*' \) ! -path "$root/usr/lib/modules/*" | while read -r b; do
    { ldd "$b" 2>/dev/null || true; } | grep -oE '/[^ ]+' || true
done | sort -u | while read -r lib; do
    [ -f "$lib" ] || continue
    case $lib in "$root"*) continue ;; esac
    # Flat into /usr/lib: the loader looks there, and in /usr/lib64 for itself.
    case $lib in */ld-linux*) cp -Lf "$lib" "$root/usr/lib64/"; cp -Lf "$lib" "$root/usr/lib/" ;;
    *) cp -Lf "$lib" "$root/usr/lib/" ;; esac
done
(cd "$root" && find . -print0 | LC_ALL=C sort -z |
    cpio --null -o --format=newc --owner=0:0 --reproducible 2>/dev/null) | gzip -9n > "$out/brianslinux-initramfs.cpio.gz"
install -m 644 "$kernel" "$out/vmlinuz"

if [ "${BRIANSLINUX_ISO:-1}" = 1 ]; then
    echo "[4/4] Bootable ISO"
    iso="$out/iso"
    rm -rf "$iso"
    mkdir -p "$iso/boot/grub"
    cp "$out/vmlinuz" "$out/brianslinux-initramfs.cpio.gz" "$iso/boot/"
    cp "$repo/distro/grub.cfg" "$iso/boot/grub/grub.cfg"
    grub-mkrescue -o "$out/brianslinux.iso" "$iso" -volid BRIANSLINUX 2>"$out/grub.log" || { cat "$out/grub.log"; die "grub-mkrescue failed"; }
    rm -rf "$iso" "$out/grub.log"
else
    echo "[4/4] ISO skipped"
fi
rm -rf "$root"
# The image contains other people's GPL software; say exactly which, so the source can be found.
{
    echo "Software from other projects in this image, by Ubuntu/Debian package and version."
    echo "Source: https://launchpad.net/ubuntu/+source/PACKAGE/VERSION"
    echo "kernel: $kver"
    # shellcheck disable=SC2016 # dpkg-query expands these itself
    dpkg-query -S "$(realpath "$kernel")" "$(realpath "$busybox")" 2>/dev/null | cut -d: -f1 | sort -u |
        xargs -r dpkg-query -W -f '${source:Package} ${source:Version}\n' 2>/dev/null || true
} > "$out/SOURCES.txt"
ls -lh "$out"
