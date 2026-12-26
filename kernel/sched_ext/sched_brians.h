#pragma once

#if defined(__bpf__)
typedef __UINT32_TYPE__ brians_u32_t;
typedef __UINT64_TYPE__ brians_u64_t;
#else
#include <stdint.h>
typedef uint32_t brians_u32_t;
typedef uint64_t brians_u64_t;
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define BRIANS_DSQ_INTERACTIVE 100ULL
#define BRIANS_DSQ_AI_TENSOR   101ULL
#define BRIANS_DSQ_HYPERVISOR  102ULL
#define BRIANS_DSQ_BATCH       103ULL

#define BRIANS_SLICE_INTERACTIVE_NS (2000000ULL)
#define BRIANS_SLICE_AI_NS          (10000000ULL)
#define BRIANS_SLICE_BATCH_NS       (20000000ULL)

typedef struct {
    brians_u32_t pid;
    brians_u32_t cgroup_class;
    brians_u64_t vruntime_ns;
    brians_u64_t assigned_dsq;
    brians_u64_t slice_ns;
} brians_sched_decision_t;

void brians_compute_sched_decision(
    brians_u32_t pid,
    brians_u32_t cgroup_class,
    brians_u64_t base_vruntime_ns,
    brians_sched_decision_t* out);

#ifdef __cplusplus
}
#endif
