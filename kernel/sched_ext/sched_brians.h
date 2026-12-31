/* SPDX-License-Identifier: GPL-2.0-only OR Apache-2.0 */
/*
 * Scheduling policy shared by the BPF scheduler, its loader and the host tests,
 * so the tests exercise exactly the arithmetic the kernel runs.
 */
#ifndef SCHED_BRIANS_H
#define SCHED_BRIANS_H

#if defined(__bpf__)
typedef __UINT32_TYPE__ brians_u32_t;
typedef __UINT64_TYPE__ brians_u64_t;
#else
#include <stdint.h>
typedef uint32_t brians_u32_t;
typedef uint64_t brians_u64_t;
#endif

/* Dispatch queues. Queue id = BRIANS_DSQ_BASE + queue index. */
#define BRIANS_DSQ_BASE        100ULL
#define BRIANS_DSQ_INTERACTIVE 100ULL
#define BRIANS_DSQ_AI_TENSOR   101ULL
#define BRIANS_DSQ_HYPERVISOR  102ULL
#define BRIANS_DSQ_BATCH       103ULL
#define BRIANS_NR_DSQ          4

/* Task classes, set per cgroup slice or per process. */
#define BRIANS_CLASS_BATCH       0u
#define BRIANS_CLASS_INTERACTIVE 1u
#define BRIANS_CLASS_AI          2u
#define BRIANS_CLASS_HYPERVISOR  3u

#define BRIANS_SLICE_INTERACTIVE_NS (2000000ULL)
#define BRIANS_SLICE_HYPERVISOR_NS  (4000000ULL)
#define BRIANS_SLICE_AI_NS          (10000000ULL)
#define BRIANS_SLICE_BATCH_NS       (20000000ULL)

#define BRIANS_INTERACTIVE_BOOST_NS (1000000ULL)
#define BRIANS_BATCH_YIELD_NS       (5000000ULL)

/* A queue with waiting tasks is served at least this often, whatever is ahead of it. */
#define BRIANS_MAX_WAIT_HYPERVISOR_NS (20000000ULL)
#define BRIANS_MAX_WAIT_AI_NS         (50000000ULL)
#define BRIANS_MAX_WAIT_BATCH_NS      (100000000ULL)

typedef struct {
	brians_u32_t pid;
	brians_u32_t cgroup_class;
	brians_u64_t vruntime_ns;
	brians_u64_t assigned_dsq;
	brians_u64_t slice_ns;
} brians_sched_decision_t;

/* Counters exported by the BPF program, indexed by queue. */
struct brians_stats {
	brians_u64_t queued[BRIANS_NR_DSQ];     /* went through a shared queue */
	brians_u64_t direct[BRIANS_NR_DSQ];     /* placed straight on an idle CPU */
	brians_u64_t dispatched[BRIANS_NR_DSQ]; /* pulled from the shared queue */
	brians_u64_t rescued[BRIANS_NR_DSQ];    /* pulled early by the max-wait rule */
	brians_u64_t runtime_ns[BRIANS_NR_DSQ];
	brians_u64_t preempts;                  /* CPUs kicked for interactive work */
};

/* Why the scheduler ended. kind stays 0 while it is attached. */
struct brians_exit {
	int kind;
	char reason[128];
	char msg[512];
};

static inline __attribute__((always_inline)) void brians_compute_sched_decision(
	brians_u32_t pid, brians_u32_t cgroup_class, brians_u64_t base_vruntime_ns,
	brians_sched_decision_t *out)
{
	out->pid = pid;
	out->cgroup_class = cgroup_class;
	out->vruntime_ns = base_vruntime_ns;

	switch (cgroup_class) {
	case BRIANS_CLASS_INTERACTIVE:
		out->assigned_dsq = BRIANS_DSQ_INTERACTIVE;
		out->slice_ns = BRIANS_SLICE_INTERACTIVE_NS;
		out->vruntime_ns = base_vruntime_ns > BRIANS_INTERACTIVE_BOOST_NS ?
			base_vruntime_ns - BRIANS_INTERACTIVE_BOOST_NS : 0;
		break;
	case BRIANS_CLASS_AI:
		out->assigned_dsq = BRIANS_DSQ_AI_TENSOR;
		out->slice_ns = BRIANS_SLICE_AI_NS;
		break;
	case BRIANS_CLASS_HYPERVISOR:
		out->assigned_dsq = BRIANS_DSQ_HYPERVISOR;
		out->slice_ns = BRIANS_SLICE_HYPERVISOR_NS;
		break;
	default:
		out->assigned_dsq = BRIANS_DSQ_BATCH;
		out->slice_ns = BRIANS_SLICE_BATCH_NS;
		out->vruntime_ns = base_vruntime_ns + BRIANS_BATCH_YIELD_NS;
		break;
	}
}

/* How long queue `idx` may wait before it jumps ahead; 0 = already first in line. */
static inline __attribute__((always_inline)) brians_u64_t brians_max_wait_ns(brians_u32_t idx)
{
	switch (idx) {
	case BRIANS_DSQ_AI_TENSOR - BRIANS_DSQ_BASE:  return BRIANS_MAX_WAIT_AI_NS;
	case BRIANS_DSQ_HYPERVISOR - BRIANS_DSQ_BASE: return BRIANS_MAX_WAIT_HYPERVISOR_NS;
	case BRIANS_DSQ_BATCH - BRIANS_DSQ_BASE:      return BRIANS_MAX_WAIT_BATCH_NS;
	default:                                      return 0;
	}
}

/* Charge `ran_ns` of CPU to a task of the given weight (100 = nice 0). */
static inline __attribute__((always_inline)) brians_u64_t brians_charge_ns(
	brians_u64_t ran_ns, brians_u32_t weight)
{
	return ran_ns * 100ULL / (weight ? weight : 1u);
}

#endif
