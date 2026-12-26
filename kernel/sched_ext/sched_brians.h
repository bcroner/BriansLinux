#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// BriansLinux eBPF sched_ext Workload Classes & Dispatch Queues (DSQs)
#define BRIANS_DSQ_INTERACTIVE 100ULL /* Wayland compositor, HID input, audio */
#define BRIANS_DSQ_AI_TENSOR   101ULL /* Local LLM inference, SIMD/GPU workers */
#define BRIANS_DSQ_HYPERVISOR  102ULL /* KVM vCPU threads */
#define BRIANS_DSQ_BATCH       103ULL /* Background indexing & builds */

#define BRIANS_SLICE_INTERACTIVE_NS (2000000ULL)  /* 2.0 ms ultra-low latency slice */
#define BRIANS_SLICE_AI_NS          (10000000ULL) /* 10.0 ms cache-hot tensor slice */
#define BRIANS_SLICE_BATCH_NS       (20000000ULL) /* 20.0 ms throughput slice */

typedef struct {
    uint32_t pid;
    uint32_t cgroup_class;
    uint64_t vruntime_ns;
    uint64_t assigned_dsq;
    uint64_t slice_ns;
} brians_sched_decision_t;

void brians_compute_sched_decision(
    uint32_t pid,
    uint32_t cgroup_class,
    uint64_t base_vruntime_ns,
    brians_sched_decision_t* out);

#ifdef __cplusplus
}
#endif
