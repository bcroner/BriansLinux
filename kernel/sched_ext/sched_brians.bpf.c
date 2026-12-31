// SPDX-License-Identifier: GPL-2.0-only
/*
 * sched_brians: a sched_ext scheduler with four vruntime-ordered queues.
 *
 *   interactive > hypervisor > AI > batch, with a maximum wait for each of the
 *   lower queues so that none can be starved.
 *
 * A task's class comes from, in order: a per-process override, its top-level
 * cgroup slice, otherwise batch. The loader fills both maps.
 *
 * The kernel types needed are declared here and relocated by CO-RE, so the object
 * builds without a vmlinux.h and loads on any kernel >= 6.12 with sched_ext.
 */
#include <linux/bpf.h>
#include <stdbool.h>
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_tracing.h>

#include "sched_brians.h"

char LICENSE[] SEC("license") = "GPL";

#define PF_KTHREAD       0x00200000u
#define SCX_DSQ_LOCAL    ((1ULL << 63) | 2)
#define SCX_KICK_PREEMPT (1ULL << 1)
#define EEXIST_ERR       17
#define NR_CPUS_MAX      1024

#pragma clang attribute push(__attribute__((preserve_access_index)), apply_to = record)
struct kernfs_node { __u64 id; };
struct cgroup {
	int level;
	struct kernfs_node *kn;
	struct cgroup *ancestors[];
};
struct css_set { struct cgroup *dfl_cgrp; };
struct sched_ext_entity { __u32 weight; };
struct task_struct {
	unsigned int flags;
	int nr_cpus_allowed;
	int pid;
	int tgid;
	struct css_set *cgroups;
	struct sched_ext_entity scx;
};
enum scx_exit_kind { SCX_EXIT_NONE = 0 };
struct scx_exit_info { enum scx_exit_kind kind; const char *reason; char *msg; };
struct scx_init_task_args;
#pragma clang attribute pop

/* libbpf matches these members to the running kernel's by name. */
struct sched_ext_ops {
	__s32 (*select_cpu)(struct task_struct *p, __s32 prev_cpu, __u64 wake_flags);
	void (*enqueue)(struct task_struct *p, __u64 enq_flags);
	void (*dispatch)(__s32 cpu, struct task_struct *prev);
	void (*running)(struct task_struct *p);
	void (*stopping)(struct task_struct *p, bool runnable);
	__s32 (*init_task)(struct task_struct *p, struct scx_init_task_args *args);
	__s32 (*init)(void);
	void (*exit)(struct scx_exit_info *ei);
	__u32 timeout_ms;
	char name[128];
};

extern __s32 scx_bpf_create_dsq(__u64 dsq_id, __s32 node) __ksym;
extern __s32 scx_bpf_select_cpu_dfl(struct task_struct *p, __s32 prev_cpu,
				    __u64 wake_flags, bool *is_idle) __ksym;
extern __s32 scx_bpf_dsq_nr_queued(__u64 dsq_id) __ksym;
extern void scx_bpf_kick_cpu(__s32 cpu, __u64 flags) __ksym;
extern __s32 scx_bpf_task_cpu(const struct task_struct *p) __ksym;
/* 6.13 renamed these three; keep both spellings so 6.12 LTS works too. */
extern void scx_bpf_dsq_insert(struct task_struct *p, __u64 dsq_id, __u64 slice,
			       __u64 enq_flags) __ksym __weak;
extern void scx_bpf_dsq_insert_vtime(struct task_struct *p, __u64 dsq_id, __u64 slice,
				     __u64 vtime, __u64 enq_flags) __ksym __weak;
extern bool scx_bpf_dsq_move_to_local(__u64 dsq_id) __ksym __weak;
extern void scx_bpf_dispatch(struct task_struct *p, __u64 dsq_id, __u64 slice,
			     __u64 enq_flags) __ksym __weak;
extern void scx_bpf_dispatch_vtime(struct task_struct *p, __u64 dsq_id, __u64 slice,
				   __u64 vtime, __u64 enq_flags) __ksym __weak;
extern bool scx_bpf_consume(__u64 dsq_id) __ksym __weak;

struct task_ctx {
	__u64 vtime;
	__u64 started_at;
	__u32 queue;	/* index of the queue it was last classified into */
};

struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctxs SEC(".maps");

/* process id (tgid) -> class */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u32);
	__type(value, __u32);
} pid_class_map SEC(".maps");

/* id of a top-level cgroup -> class */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 256);
	__type(key, __u64);
	__type(value, __u32);
} cgroup_class_map SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct brians_stats);
} stats_map SEC(".maps");

/* queue index of the task on each CPU */
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, NR_CPUS_MAX);
	__type(key, __u32);
	__type(value, __u32);
} cpu_queue_map SEC(".maps");

static __u64 vtime_now[BRIANS_NR_DSQ];
static __u64 last_served[BRIANS_NR_DSQ];

/* read by the loader after the scheduler exits */
struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct brians_exit);
} exit_map SEC(".maps");

static __always_inline struct brians_stats *stats(void)
{
	__u32 zero = 0;

	return bpf_map_lookup_elem(&stats_map, &zero);
}

static __always_inline void insert(struct task_struct *p, __u64 dsq, __u64 slice, __u64 flags)
{
	if (bpf_ksym_exists(scx_bpf_dsq_insert))
		scx_bpf_dsq_insert(p, dsq, slice, flags);
	else
		scx_bpf_dispatch(p, dsq, slice, flags);
}

static __always_inline void insert_vtime(struct task_struct *p, __u64 dsq, __u64 slice,
					 __u64 vtime, __u64 flags)
{
	if (bpf_ksym_exists(scx_bpf_dsq_insert_vtime))
		scx_bpf_dsq_insert_vtime(p, dsq, slice, vtime, flags);
	else
		scx_bpf_dispatch_vtime(p, dsq, slice, vtime, flags);
}

static __always_inline bool move_to_local(__u64 dsq)
{
	if (bpf_ksym_exists(scx_bpf_dsq_move_to_local))
		return scx_bpf_dsq_move_to_local(dsq);
	return scx_bpf_consume(dsq);
}

static __always_inline __u32 classify(struct task_struct *p)
{
	struct cgroup *cg, *top = NULL;
	__u32 tgid = p->tgid, *cls;
	__u64 id;

	cls = bpf_map_lookup_elem(&pid_class_map, &tgid);
	if (cls)
		return *cls;

	/* Kernel threads finish I/O and softirq work that everything waits on. */
	if (p->flags & PF_KTHREAD)
		return BRIANS_CLASS_INTERACTIVE;

	cg = BPF_CORE_READ(p, cgroups, dfl_cgrp);
	if (!cg || BPF_CORE_READ(cg, level) < 1)
		return BRIANS_CLASS_BATCH;
	bpf_core_read(&top, sizeof(top), &cg->ancestors[1]);
	id = BPF_CORE_READ(top, kn, id);
	cls = bpf_map_lookup_elem(&cgroup_class_map, &id);
	return cls ? *cls : BRIANS_CLASS_BATCH;
}

/* Classify p and work out its queue, slice and place in that queue. */
static __always_inline __u32 decide(struct task_struct *p, struct task_ctx *tc,
				    brians_sched_decision_t *d)
{
	__u32 q;
	__u64 now, floor;

	brians_compute_sched_decision(p->pid, classify(p), 0, d);
	q = (d->assigned_dsq - BRIANS_DSQ_BASE) & (BRIANS_NR_DSQ - 1);

	now = vtime_now[q];
	/* Sleeping earns at most one slice of credit; so does changing class. */
	floor = now > d->slice_ns ? now - d->slice_ns : 0;
	if (tc->queue != q) {
		tc->queue = q;
		tc->vtime = now;
	} else if ((__s64)(tc->vtime - floor) < 0) {
		tc->vtime = floor;
	}
	brians_compute_sched_decision(d->pid, d->cgroup_class, tc->vtime, d);
	return q;
}

SEC("struct_ops/brians_select_cpu")
__s32 BPF_PROG(brians_select_cpu, struct task_struct *p, __s32 prev_cpu, __u64 wake_flags)
{
	brians_sched_decision_t d;
	struct brians_stats *st;
	struct task_ctx *tc;
	bool idle = false;
	__s32 cpu;
	__u32 q;

	cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &idle);
	if (!idle)
		return cpu;
	tc = bpf_task_storage_get(&task_ctxs, p, 0, 0);
	if (!tc)
		return cpu;

	q = decide(p, tc, &d);
	insert(p, SCX_DSQ_LOCAL, d.slice_ns, 0);
	st = stats();
	if (st)
		st->direct[q & (BRIANS_NR_DSQ - 1)]++;
	return cpu;
}

SEC("struct_ops/brians_enqueue")
void BPF_PROG(brians_enqueue, struct task_struct *p, __u64 enq_flags)
{
	struct brians_stats *st = stats();
	brians_sched_decision_t d;
	struct task_ctx *tc;
	__u32 q, cpu, *running;

	tc = bpf_task_storage_get(&task_ctxs, p, 0, 0);
	if (!tc) {
		insert(p, SCX_DSQ_LOCAL, BRIANS_SLICE_BATCH_NS, enq_flags);
		return;
	}
	q = decide(p, tc, &d) & (BRIANS_NR_DSQ - 1);

	/* Per-CPU kernel threads can run nowhere else; don't make them queue. */
	if ((p->flags & PF_KTHREAD) && p->nr_cpus_allowed == 1) {
		insert(p, SCX_DSQ_LOCAL, d.slice_ns, enq_flags);
		if (st)
			st->direct[q]++;
		return;
	}

	/* The wait clock starts when a queue goes from empty to occupied. */
	if (scx_bpf_dsq_nr_queued(d.assigned_dsq) == 0)
		last_served[q] = bpf_ktime_get_ns();
	insert_vtime(p, d.assigned_dsq, d.slice_ns, d.vruntime_ns, enq_flags);
	if (st)
		st->queued[q]++;

	if (d.cgroup_class != BRIANS_CLASS_INTERACTIVE)
		return;
	/* Interactive work doesn't wait out somebody else's slice. */
	cpu = scx_bpf_task_cpu(p);
	running = bpf_map_lookup_elem(&cpu_queue_map, &cpu);
	if (running && *running != BRIANS_DSQ_INTERACTIVE - BRIANS_DSQ_BASE) {
		scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
		if (st)
			st->preempts++;
	}
}

static __always_inline bool serve(__u32 q, __u64 now, bool rescue)
{
	struct brians_stats *st;

	if (!move_to_local(BRIANS_DSQ_BASE + q))
		return false;
	last_served[q] = now;
	st = stats();
	if (st) {
		st->dispatched[q]++;
		if (rescue)
			st->rescued[q]++;
	}
	return true;
}

static __always_inline bool overdue(__u32 q, __u64 now)
{
	return scx_bpf_dsq_nr_queued(BRIANS_DSQ_BASE + q) > 0 &&
	       (__s64)(now - last_served[q] - brians_max_wait_ns(q)) > 0;
}

SEC("struct_ops/brians_dispatch")
void BPF_PROG(brians_dispatch, __s32 cpu, struct task_struct *prev)
{
	const __u32 inter = BRIANS_DSQ_INTERACTIVE - BRIANS_DSQ_BASE;
	const __u32 ai = BRIANS_DSQ_AI_TENSOR - BRIANS_DSQ_BASE;
	const __u32 hyp = BRIANS_DSQ_HYPERVISOR - BRIANS_DSQ_BASE;
	const __u32 batch = BRIANS_DSQ_BATCH - BRIANS_DSQ_BASE;
	__u64 now = bpf_ktime_get_ns();

	if (overdue(batch, now) && serve(batch, now, true))
		return;
	if (overdue(ai, now) && serve(ai, now, true))
		return;
	if (overdue(hyp, now) && serve(hyp, now, true))
		return;

	if (serve(inter, now, false) || serve(hyp, now, false) || serve(ai, now, false))
		return;
	serve(batch, now, false);
}

SEC("struct_ops/brians_running")
void BPF_PROG(brians_running, struct task_struct *p)
{
	struct task_ctx *tc = bpf_task_storage_get(&task_ctxs, p, 0, 0);
	__u32 cpu = bpf_get_smp_processor_id(), q;

	if (!tc)
		return;
	q = tc->queue & (BRIANS_NR_DSQ - 1);
	tc->started_at = bpf_ktime_get_ns();
	if ((__s64)(tc->vtime - vtime_now[q]) > 0)
		vtime_now[q] = tc->vtime;
	bpf_map_update_elem(&cpu_queue_map, &cpu, &q, BPF_ANY);
}

SEC("struct_ops/brians_stopping")
void BPF_PROG(brians_stopping, struct task_struct *p, bool runnable)
{
	struct task_ctx *tc = bpf_task_storage_get(&task_ctxs, p, 0, 0);
	struct brians_stats *st = stats();
	__u64 ran;

	if (!tc || !tc->started_at)
		return;
	ran = bpf_ktime_get_ns() - tc->started_at;
	tc->vtime += brians_charge_ns(ran, p->scx.weight);
	if (st)
		st->runtime_ns[tc->queue & (BRIANS_NR_DSQ - 1)] += ran;
}

SEC("struct_ops.s/brians_init_task")
__s32 BPF_PROG(brians_init_task, struct task_struct *p, struct scx_init_task_args *args)
{
	struct task_ctx *tc;

	tc = bpf_task_storage_get(&task_ctxs, p, 0, BPF_LOCAL_STORAGE_GET_F_CREATE);
	if (!tc)
		return -12; /* ENOMEM */
	tc->queue = BRIANS_DSQ_BATCH - BRIANS_DSQ_BASE;
	tc->vtime = vtime_now[BRIANS_DSQ_BATCH - BRIANS_DSQ_BASE];
	return 0;
}

SEC("struct_ops.s/brians_init")
__s32 BPF_PROG(brians_init)
{
	__s32 i, err;

	bpf_for(i, 0, BRIANS_NR_DSQ) {
		err = scx_bpf_create_dsq(BRIANS_DSQ_BASE + i, -1);
		if (err && err != -EEXIST_ERR)
			return err;
	}
	return 0;
}

SEC("struct_ops/brians_exit")
void BPF_PROG(brians_exit, struct scx_exit_info *ei)
{
	__u32 zero = 0;
	struct brians_exit *e = bpf_map_lookup_elem(&exit_map, &zero);

	if (!e)
		return;
	bpf_probe_read_kernel_str(e->reason, sizeof(e->reason), BPF_CORE_READ(ei, reason));
	bpf_probe_read_kernel_str(e->msg, sizeof(e->msg), BPF_CORE_READ(ei, msg));
	e->kind = BPF_CORE_READ(ei, kind);
}

SEC(".struct_ops.link")
struct sched_ext_ops brians_ops = {
	.select_cpu = (void *)brians_select_cpu,
	.enqueue    = (void *)brians_enqueue,
	.dispatch   = (void *)brians_dispatch,
	.running    = (void *)brians_running,
	.stopping   = (void *)brians_stopping,
	.init_task  = (void *)brians_init_task,
	.init       = (void *)brians_init,
	.exit       = (void *)brians_exit,
	.timeout_ms = 10000,
	.name       = "brians",
};
