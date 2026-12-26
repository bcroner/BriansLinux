# BriansLinux

**Custom eBPF `sched_ext` Kernel Subsystems, Out-of-Tree Zero-Copy Driver, C++20 PID 1 Init & Atomic Distro Builder**

`BriansLinux` is a full-stack Linux operating system engineering repository combining custom Linux kernel subsystems, an eBPF `sched_ext` (`struct_ops`) latency- and AI-aware task scheduler, a dependency-graph C++20 PID 1 parallel service supervisor (`brians-init`), an atomic content-addressed package manager (`bpkg`), a Wayland desktop session manager, and a live QEMU-verified initramfs distro builder.

---

## System Architecture

```mermaid
flowchart TB
    subgraph Desktop["Wayland Desktop & Hypervisor Layer (userspace/desktop/)"]
        WL["WaylandDesktopSession (interactive.slice -> DSQ 100)"]
        TRIAD["BriansTriadOS / BriansOmnibus Daemons (ai.slice -> DSQ 101/102)"]
    end

    subgraph Userspace["PID 1 Supervisor & Atomic Package Store (userspace/)"]
        INIT["brians-init (C++20 Topological Parallel Wave PID 1)"]
        BPKG["bpkg (FNV-1a Content-Addressed Atomic Generation Store)"]
    end

    subgraph Kernel["Linux Kernel Subsystems (kernel/)"]
        SCHED["sched_brians.bpf.c (eBPF sched_ext DSQ 100..103 Scheduler)"]
        ZEROIO["brians_zero_io.ko (/dev/brians_zero_io Lockless Ring Driver)"]
    end

    subgraph Distro["Distro Image Builder & QEMU Verification (distro/)"]
        ISO["build_distro_iso.sh (glibc + BusyBox + brians-init cpio.gz)"]
        QEMU["boot_qemu_linux.sh (Live x86_64 Kernel Serial Boot Verifier)"]
    end

    WL & TRIAD --> INIT
    INIT & BPKG --> SCHED & ZEROIO
    INIT & BPKG --> ISO --> QEMU
```

---

## eBPF `sched_ext` Dispatch Queues (`kernel/sched_ext/`)

| Dispatch Queue (DSQ) | Constant | Target Workload | Time Slice | Scheduling Policy |
| :--- | :--- | :--- | :--- | :--- |
| **`DSQ 100`** | `BRIANS_DSQ_INTERACTIVE` | Wayland compositor, HID input, PipeWire audio | `2.0 ms` | Preemptive `vruntime` boost (`-1.0 ms`) for zero frame drops |
| **`DSQ 101`** | `BRIANS_DSQ_AI_TENSOR` | Local LLM inference, SIMD/GPU tensor workers | `10.0 ms` | Cache-hot execution slice minimizing L2/L3 thrashing |
| **`DSQ 102`** | `BRIANS_DSQ_HYPERVISOR` | KVM vCPU threads (`BriansOmnibus` / `BriansTriadOS`) | `4.0 ms` | Balanced low-jitter VM exit responsiveness |
| **`DSQ 103`** | `BRIANS_DSQ_BATCH` | Background indexing, builds, package compression | `20.0 ms` | Throughput slice with `+5.0 ms` `vruntime` yield |

---

## Build, Kernel Module Compilation & Live QEMU Boot

```bash
# 1. Compile eBPF sched_ext bytecode & out-of-tree kernel module (.ko)
clang -O2 -g -target bpf -Ikernel/sched_ext -c kernel/sched_ext/sched_brians.bpf.c -o kernel/sched_ext/sched_brians.bpf.o
make -C /lib/modules/$(uname -r)/build M=$(pwd)/kernel modules

# 2. Build C++20 PID 1 init, atomic bpkg, Wayland session & kernel policy tests
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
cmake --build . -j$(nproc)
./kernel_policy_test
./userspace/brians-init --self-test
./userspace/bpkg --self-test
./userspace/wayland_session_test
cd ..

# 3. Assemble initramfs (with glibc & BusyBox) and boot live Linux kernel in QEMU
./distro/build_distro_iso.sh ./build ./dist
./distro/boot_qemu_linux.sh ./dist
```

---

## Atomic Package & Generation Rollback (`bpkg`)

`bpkg` hashes every package payload with 64-bit FNV-1a (`AtomicPackageStore::fnv1a_64`) and commits immutable `SystemGeneration` snapshots (`0, 1, 2, ...`). Rolling back to any prior generation (`rollback_to(gen_id)`) switches the active manifest atomically without partial-upgrade states.

---

## License & Citation

* **Kernel & eBPF (`kernel/`):** `GPL-2.0-only`
* **Userspace & Distro Tooling (`userspace/`, `distro/`):** Dual-licensed under `Apache-2.0 OR GPL-3.0-only`
* **Author:** Brian Edward Croner / RZN AI, LLC (`ORCID: 0000-0002-1920-5060`)
