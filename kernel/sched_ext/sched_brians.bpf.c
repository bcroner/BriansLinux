// SPDX-License-Identifier: GPL-2.0-only
// BriansLinux eBPF sched_ext (struct_ops) Latency & AI-Workload Task Scheduler

#include "sched_brians.h"

#if defined(__bpf__)
#include <linux/bpf.h>
#include <bpf/bpf_helpers.h>

char LICENSE[] SEC("license") = "GPL";

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 16384);
    __type(key, __u32);
    __type(value, __u32);
} pid_class_map SEC(".maps");

SEC("struct_ops/brians_select_cpu")
int brians_select_cpu(void* p, int prev_cpu, unsigned long wake_flags) {
    (void)p;
    (void)wake_flags;
    return prev_cpu;
}

SEC("struct_ops/brians_enqueue")
void brians_enqueue(void* p, unsigned long enq_flags) {
    (void)p;
    (void)enq_flags;
}
#endif

void brians_compute_sched_decision(
    uint32_t pid,
    uint32_t cgroup_class,
    uint64_t base_vruntime_ns,
    brians_sched_decision_t* out)
{
    if (!out) return;
    out->pid = pid;
    out->cgroup_class = cgroup_class;

    switch (cgroup_class) {
        case 1: // Interactive Wayland / HID
            out->assigned_dsq = BRIANS_DSQ_INTERACTIVE;
            out->slice_ns     = BRIANS_SLICE_INTERACTIVE_NS;
            out->vruntime_ns  = (base_vruntime_ns > 1000000ULL) ? (base_vruntime_ns - 1000000ULL) : 0ULL;
            break;
        case 2: // AI / Tensor / SIMD
            out->assigned_dsq = BRIANS_DSQ_AI_TENSOR;
            out->slice_ns     = BRIANS_SLICE_AI_NS;
            out->vruntime_ns  = base_vruntime_ns;
            break;
        case 3: // KVM Hypervisor vCPU
            out->assigned_dsq = BRIANS_DSQ_HYPERVISOR;
            out->slice_ns     = BRIANS_SLICE_INTERACTIVE_NS * 2ULL;
            out->vruntime_ns  = base_vruntime_ns;
            break;
        default: // Batch / Background
            out->assigned_dsq = BRIANS_DSQ_BATCH;
            out->slice_ns     = BRIANS_SLICE_BATCH_NS;
            out->vruntime_ns  = base_vruntime_ns + 5000000ULL;
            break;
    }
}
