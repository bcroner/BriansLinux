/* SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only */
/*
 * brians-sched: loads the sched_brians BPF scheduler, tells it which cgroup slices
 * belong to which class, and keeps it attached. When this process exits, for any
 * reason, the kernel detaches the scheduler and falls back to its default one.
 */
#define _GNU_SOURCE
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sched_brians.h"

#define DEFAULT_OBJ    "/usr/lib/brianslinux/sched_brians.bpf.o"
#define DEFAULT_CGROOT "/sys/fs/cgroup"
#define DEFAULT_STATS  "/run/brians-sched.stats"

static const char *const queue_names[BRIANS_NR_DSQ] = { "interactive", "ai", "hypervisor", "batch" };

static const struct { const char *slice; uint32_t cls; } slices[] = {
	{ "interactive.slice", BRIANS_CLASS_INTERACTIVE },
	{ "ai.slice",          BRIANS_CLASS_AI },
	{ "hypervisor.slice",  BRIANS_CLASS_HYPERVISOR },
	{ "system.slice",      BRIANS_CLASS_BATCH },
};

static int verbose;

static int log_libbpf(enum libbpf_print_level lvl, const char *fmt, va_list ap)
{
	if (lvl == LIBBPF_DEBUG && !verbose)
		return 0;
	return vfprintf(stderr, fmt, ap);
}

static int parse_class(const char *s)
{
	if (!strcmp(s, "batch"))       return BRIANS_CLASS_BATCH;
	if (!strcmp(s, "interactive")) return BRIANS_CLASS_INTERACTIVE;
	if (!strcmp(s, "ai"))          return BRIANS_CLASS_AI;
	if (!strcmp(s, "hypervisor"))  return BRIANS_CLASS_HYPERVISOR;
	return -1;
}

/* A cgroup directory's inode number is the id the BPF side sees. */
static void map_slices(int map_fd, const char *cgroot)
{
	for (size_t i = 0; i < sizeof(slices) / sizeof(slices[0]); i++) {
		char path[512];
		struct stat st;

		snprintf(path, sizeof(path), "%s/%s", cgroot, slices[i].slice);
		if (mkdir(path, 0755) && errno != EEXIST) {
			fprintf(stderr, "brians-sched: %s: %s\n", path, strerror(errno));
			continue;
		}
		if (stat(path, &st) == 0) {
			uint64_t id = st.st_ino;

			if (bpf_map_update_elem(map_fd, &id, &slices[i].cls, BPF_ANY))
				fprintf(stderr, "brians-sched: map %s: %s\n", path, strerror(errno));
		}
	}
}

static int write_stats(int map_fd, const char *path)
{
	int ncpu = libbpf_num_possible_cpus();
	struct brians_stats sum = { 0 }, *per;
	uint32_t zero = 0;
	char tmp[512];
	FILE *f;

	if (ncpu < 1 || !(per = calloc((size_t)ncpu, sizeof(*per))))
		return -1;
	if (bpf_map_lookup_elem(map_fd, &zero, per)) {
		free(per);
		return -1;
	}
	for (int c = 0; c < ncpu; c++) {
		for (int q = 0; q < BRIANS_NR_DSQ; q++) {
			sum.queued[q]     += per[c].queued[q];
			sum.direct[q]     += per[c].direct[q];
			sum.dispatched[q] += per[c].dispatched[q];
			sum.rescued[q]    += per[c].rescued[q];
			sum.runtime_ns[q] += per[c].runtime_ns[q];
		}
		sum.preempts += per[c].preempts;
	}
	free(per);

	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	f = fopen(tmp, "we");
	if (!f)
		return -1;
	fprintf(f, "%-12s %12s %12s %12s %10s %12s\n",
		"queue", "direct", "queued", "dispatched", "rescued", "runtime_ms");
	for (int q = 0; q < BRIANS_NR_DSQ; q++)
		fprintf(f, "%-12s %12" PRIu64 " %12" PRIu64 " %12" PRIu64 " %10" PRIu64 " %12" PRIu64 "\n",
			queue_names[q], sum.direct[q], sum.queued[q], sum.dispatched[q],
			sum.rescued[q], sum.runtime_ns[q] / 1000000);
	fprintf(f, "preempts %" PRIu64 "\n", sum.preempts);
	if (fclose(f))
		return -1;
	return rename(tmp, path);
}

static void notify_ready(void)
{
	const char *s = getenv("NOTIFY_FD");
	int fd = s ? atoi(s) : -1;

	if (fd > 2) {
		if (write(fd, "READY=1\n", 8) < 0)
			perror("brians-sched: notify");
		close(fd);
	}
}

static void usage(void)
{
	puts("usage: brians-sched [options]\n"
	     "  --obj FILE         BPF object (default " DEFAULT_OBJ ")\n"
	     "  --cgroup-root DIR  cgroup v2 mount (default " DEFAULT_CGROOT ")\n"
	     "  --stats FILE       counters, rewritten every second (default " DEFAULT_STATS ")\n"
	     "  --pid PID=CLASS    class for one process: interactive, ai, hypervisor, batch\n"
	     "  -v                 libbpf debug output");
}

/* True once the kernel has thrown the scheduler out; says why. */
static int kicked_out(int exit_fd)
{
	struct brians_exit e;
	uint32_t zero = 0;

	if (bpf_map_lookup_elem(exit_fd, &zero, &e) || !e.kind)
		return 0;
	fprintf(stderr, "brians-sched: kernel ended the scheduler: %s: %s\n", e.reason, e.msg);
	return 1;
}

int main(int argc, char **argv)
{
	const char *obj_path = DEFAULT_OBJ, *cgroot = DEFAULT_CGROOT, *stats_path = DEFAULT_STATS;
	static const struct option opts[] = {
		{ "obj", required_argument, 0, 'o' },   { "cgroup-root", required_argument, 0, 'c' },
		{ "stats", required_argument, 0, 's' }, { "pid", required_argument, 0, 'p' },
		{ "help", no_argument, 0, 'h' },        { 0, 0, 0, 0 },
	};
	struct { uint32_t pid; uint32_t cls; } pids[64];
	int npids = 0, c, rc = 1;

	while ((c = getopt_long(argc, argv, "vh", opts, NULL)) != -1) {
		switch (c) {
		case 'o': obj_path = optarg; break;
		case 'c': cgroot = optarg; break;
		case 's': stats_path = optarg; break;
		case 'v': verbose = 1; break;
		case 'h': usage(); return 0;
		case 'p': {
			char *eq = strchr(optarg, '=');
			int cls = eq ? parse_class(eq + 1) : -1;

			if (cls < 0 || atoi(optarg) <= 0 || npids == 64) {
				fprintf(stderr, "brians-sched: bad --pid %s\n", optarg);
				return 2;
			}
			pids[npids].pid = (uint32_t)atoi(optarg);
			pids[npids++].cls = (uint32_t)cls;
			break;
		}
		default: usage(); return 2;
		}
	}

	if (access("/sys/kernel/sched_ext", F_OK)) {
		fprintf(stderr, "brians-sched: this kernel has no sched_ext (needs 6.12+ with "
				"CONFIG_SCHED_CLASS_EXT)\n");
		return 1;
	}

	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGTERM);
	sigaddset(&mask, SIGINT);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	int sfd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);

	libbpf_set_print(log_libbpf);
	struct bpf_object *obj = bpf_object__open_file(obj_path, NULL);
	if (!obj) {
		fprintf(stderr, "brians-sched: open %s: %s\n", obj_path, strerror(errno));
		return 1;
	}
	if (bpf_object__load(obj)) {
		fprintf(stderr, "brians-sched: load failed: %s\n", strerror(errno));
		goto out;
	}

	int cg_fd = bpf_object__find_map_fd_by_name(obj, "cgroup_class_map");
	int pid_fd = bpf_object__find_map_fd_by_name(obj, "pid_class_map");
	int stats_fd = bpf_object__find_map_fd_by_name(obj, "stats_map");
	int exit_fd = bpf_object__find_map_fd_by_name(obj, "exit_map");
	struct bpf_map *ops = bpf_object__find_map_by_name(obj, "brians_ops");
	if (cg_fd < 0 || pid_fd < 0 || stats_fd < 0 || exit_fd < 0 || !ops) {
		fprintf(stderr, "brians-sched: %s is not a sched_brians object\n", obj_path);
		goto out;
	}
	map_slices(cg_fd, cgroot);
	for (int i = 0; i < npids; i++)
		bpf_map_update_elem(pid_fd, &pids[i].pid, &pids[i].cls, BPF_ANY);

	struct bpf_link *link = bpf_map__attach_struct_ops(ops);
	if (!link) {
		fprintf(stderr, "brians-sched: attach failed: %s\n", strerror(errno));
		goto out;
	}
	printf("brians-sched: attached\n");
	fflush(stdout);
	write_stats(stats_fd, stats_path);
	notify_ready();

	rc = 0;
	for (;;) {
		struct pollfd pfd = { .fd = sfd, .events = POLLIN };

		if (poll(&pfd, 1, 1000) > 0)
			break;
		write_stats(stats_fd, stats_path);
		if (kicked_out(exit_fd)) {
			rc = 1;	/* the kernel threw the scheduler out; let init restart us */
			break;
		}
	}
	write_stats(stats_fd, stats_path);
	bpf_link__destroy(link);
	printf("brians-sched: detached\n");
out:
	bpf_object__close(obj);
	return rc;
}
