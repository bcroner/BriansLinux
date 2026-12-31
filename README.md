# BriansLinux

A small Linux distribution with its own scheduler, zero-copy IPC driver, PID 1, package manager and desktop session. It builds into one ISO that boots on BIOS and UEFI machines, and every change is tested by booting it.

| Part | What it does | Where |
| :--- | :--- | :--- |
| **`sched_brians`** | `sched_ext` (eBPF) CPU scheduler with separate queues for interactive, AI, hypervisor and batch work | `kernel/sched_ext/`, `userspace/sched/` |
| **`brians_zero_io`** | Kernel module: shared-memory ring buffers between processes, `/dev/brians_zero_io` | `kernel/drivers/` |
| **`brians-init`** | C++20 PID 1: starts services in parallel by dependency, supervises and restarts them, shuts down cleanly | `userspace/init/` |
| **`bpkg`** | Package manager: content-addressed store, atomic upgrades, rollback | `userspace/bpkg/` |
| **`brians-net`** | DHCP networking, using [BriansSoftwareNet](https://github.com/bcroner/BriansSoftwareNet) as the client | `userspace/net/` |
| **`brians-session`** | Wayland session launcher | `userspace/desktop/` |
| **Image builder** | initramfs, ISO and the QEMU tests | `distro/` |

```mermaid
flowchart TB
    ISO["brianslinux.iso (GRUB)"] --> K["Linux 6.12+"] --> INIT["brians-init (PID 1)"]
    INIT --> SCHED["brians-sched"] -->|loads| BPF["sched_brians (sched_ext)"]
    INIT --> MOD["load-modules"] -->|loads| ZIO["brians_zero_io"]
    INIT --> NET["brians-net"]
    INIT --> DATA["mount-data: /var/lib"] --- BPKG["bpkg store"]
    INIT --> DESK["brians-session"] --> WL["Wayland compositor and apps"]
    INIT -->|"each service in its cgroup slice"| BPF
```

## Try it

With `brianslinux.iso` from a release or from your own build:

```bash
qemu-system-x86_64 -m 1G -smp 2 -cdrom brianslinux.iso              # add -accel kvm on Linux
```

The console logs in as root with no password, so treat it as a live system for trying things out. The system runs from memory. To keep `/var/lib` (packages included), attach a disk with an ext4 filesystem labelled `BRIANS-DATA`:

```bash
mke2fs -t ext4 -L BRIANS-DATA data.img 1G
qemu-system-x86_64 -m 1G -smp 2 -cdrom brianslinux.iso -drive file=data.img,format=raw,if=virtio
```

## Build

On Ubuntu 24.04. The kernel has to be 6.12 or newer for `sched_ext`, hence the HWE packages.

```bash
sudo apt install build-essential cmake clang llvm libbpf-dev linux-{image,headers}-virtual-hwe-24.04 \
    kmod zstd cpio busybox-static grub-pc-bin grub-efi-amd64-bin grub-common xorriso mtools \
    qemu-system-x86 ovmf e2fsprogs weston udev xkb-data fonts-dejavu-core fonts-dejavu-mono
git submodule update --init

export KVER=$(ls /lib/modules | grep -- -generic | sort -V | tail -n1)
export BRIANSLINUX_KERNEL=/boot/vmlinuz-$KVER        # sudo chmod a+r it if need be
make -C kernel KDIR=/lib/modules/$KVER/build
cmake -B build && cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure

./distro/build_distro_iso.sh build dist
./distro/boot_qemu_linux.sh dist                     # the full boot test
./distro/boot_qemu_linux.sh --shell dist             # or just use it

BRIANSLINUX_DESKTOP=1 ./distro/build_distro_iso.sh build dist-desktop   # graphical image
./distro/test_desktop.py dist-desktop
```

On macOS, CMake builds `bpkg` and the portable tests only.

## Scheduler

| Queue | Class, cgroup slice | Slice | Longest wait |
| :--- | :--- | :--- | :--- |
| 100 | interactive: `interactive.slice`, kernel threads | 2 ms | always served first |
| 102 | hypervisor: `hypervisor.slice` | 4 ms | 20 ms |
| 101 | AI: `ai.slice` | 10 ms | 50 ms |
| 103 | batch: `system.slice` and everything else | 20 ms | 100 ms |

Queues are served in the order of the table, and by weighted virtual runtime within a queue. A task waking into the interactive queue preempts lower-class work on its CPU. "Longest wait" is what stops starvation: a non-empty queue that hasn't been served for that long goes first.

`brians-sched` loads the scheduler and stays running. If it stops or crashes, the kernel goes back to its default scheduler by itself. `brians-sched --pid PID=ai` sets the class of a single process. Counters are in `/run/brians-sched.stats`.

## Zero-copy ring

Each open of `/dev/brians_zero_io` is one single-producer, single-consumer ring. Pass the descriptor to another process by `fork()` or over a unix socket. The data pages are mapped twice in a row, so a record is always contiguous. `kernel/drivers/brians_zero_io.h` is the ABI, and `brians_zero_io_ring.h` is a header-only C/C++ client:

```c
struct brians_zero_io_create c = { .data_bytes = 1 << 20 };
int fd = open("/dev/brians_zero_io", O_RDWR);
ioctl(fd, BRIANS_ZERO_IO_CREATE, &c);
void *m = mmap(NULL, c.mmap_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
zio_ring_t r = zio_attach(m, c.page_bytes, c.data_bytes);

void *p = zio_reserve(&r, len);        /* producer: NULL when full; poll() for POLLOUT */
/* ...write len bytes at p... */
zio_commit(&r, len);
ioctl(fd, BRIANS_ZERO_IO_NOTIFY);      /* wakes the other side's poll() */

const void *q = zio_peek(&r, &len);    /* consumer: NULL when empty; poll() for POLLIN */
zio_release(&r, len);
```

## Services

One file per service in `/etc/brians-init/NAME.unit`:

```ini
Exec=/usr/bin/my-server --port 80
Type=notify                 # simple | oneshot | notify (writes READY=1 to $NOTIFY_FD)
Slice=ai.slice              # also decides the scheduler queue
After=net                   # order only
Requires=data               # order, and skipped if it didn't come up
Restart=on-failure          # no | on-failure | always
```

(Comments go on lines of their own in a real file.) Also: `Env`, `Console=yes`, `ConditionPathExists`, `ConditionKernelCommandLine`, `StartTimeout`, `StopTimeout`. Restarts back off from 100 ms to 5 s, and a service that starts 5 times in 30 s is marked failed.

```bash
brians-initctl status
brians-initctl restart net
brians-initctl poweroff
brians-init --check DIR     # validate units and show the start order
```

Logs are in `/run/brians-init/log/`.

## Packages

```bash
bpkg build ./tree -n hello -v 1.0 -d libfoo -o hello.bpkg   # tree/usr/bin/hello, ...
bpkg install hello.bpkg                                     # generation 1
bpkg install hello-2.bpkg                                   # generation 2
bpkg rollback                                               # back to 1
bpkg generations; bpkg verify; bpkg gc 3
```

A `.bpkg` is a plain tar file, and the same tree always gives the same bytes. Packages are identified by the SHA-256 of their contents, modes and metadata. Each change builds a complete new generation and then switches one symlink with `rename()`, so a crash leaves you with either the old system or the new one. Installed files appear under `/var/lib/bpkg/current/root`, which is on the default `PATH`.

`bpkg verify` detects changed files, but packages aren't signed: installing one means trusting where you got it.

## Desktop

`brians-session` starts the first installed compositor in `/etc/brianslinux/session.conf` (`triad-wayland`, then Weston), waits until it accepts clients, and starts the listed daemons that exist. Images built with `BRIANSLINUX_DESKTOP=1` include Weston; choose "BriansLinux desktop" in the boot menu. Rendering is in software.

## What is tested

`ctest` covers unit parsing and ordering, supervision of real processes, the package format and store (hostile archives included), the ring under two racing threads, and a headless Wayland session. `boot_qemu_linux.sh` then boots the image four times (twice with a data disk, then the ISO on BIOS and on UEFI) and `brians-verify` checks the live system: the scheduler with every class overloaded, 100,000 messages through the driver, DHCP, package rollback across a reboot, and a clean shutdown. `test_desktop.py` types into a terminal window with a virtual keyboard.

## Limits

- x86-64 only for the image and boot scripts. The code itself isn't architecture-specific, but hasn't been run on ARM64.
- Tested in virtual machines, not on physical hardware. The image has drivers for common wired network cards, USB input and virtual displays; no Wi-Fi, and no GPU firmware.
- There is no installer: it runs live from the ISO, with `/var/lib` optionally on disk.
- The kernel module isn't signed, so Secure Boot must be off.

## License and citation

`kernel/` is `GPL-2.0-only`; everything else is `Apache-2.0 OR GPL-3.0-only`. See `LICENSE`. Images also contain the Ubuntu kernel, BusyBox and, for the desktop, Weston and its libraries under their own licenses; `SOURCES.txt` next to each ISO lists the kernel and BusyBox versions.

Brian Edward Croner / RZN AI, LLC (ORCID [0000-0002-1920-5060](https://orcid.org/0000-0002-1920-5060)). See `CITATION.cff`.
