# BriansLinux

**Next-Generation Linux Kernel Subsystems, eBPF `sched_ext` Scheduler, PID 1 Parallel Init & Atomic Distro Builder**

`BriansLinux` is a full-stack Linux operating system engineering repository combining custom Linux kernel modules, an eBPF `sched_ext` latency-aware task scheduler, a dependency-graph C++20 PID 1 service supervisor (`brians-init`), an atomic content-addressed package manager (`bpkg`), and an automated UEFI bootable kernel + initramfs ISO builder verified under QEMU.

## Repository Architecture

```text
BriansLinux/
├── kernel/
│   ├── sched_ext/              # Custom eBPF sched_ext (struct_ops) AI & interactive task scheduler
│   └── drivers/                # Out-of-tree Linux kernel character & zero-copy io_uring buffer driver
├── userspace/
│   ├── init/                   # brians-init: Sub-200ms C++20 PID 1 parallel service & cgroup v2 supervisor
│   └── bpkg/                   # bpkg: Atomic content-addressed package & overlayfs snapshot manager
├── distro/
│   └── build_distro_iso.sh     # Automated Linux bzImage + initramfs + UEFI ISO builder & QEMU boot test
├── CMakeLists.txt              # Top-level C17 / C++20 build configuration
└── .github/workflows/ci.yml    # Automated kernel module, eBPF, userspace & QEMU boot CI
```

## Quick Start

```bash
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build . -j
```
