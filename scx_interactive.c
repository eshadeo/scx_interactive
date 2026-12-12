/* SPDX-License-Identifier: GPL-2.0 */
/* Based on the scx_simple loader, Copyright (c) 2022 Meta Platforms, Inc. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <assert.h>
#include <libgen.h>
#include <bpf/bpf.h>
#include <scx/common.h>
#include "scx_interactive.bpf.skel.h"

#define NR_STATS 8

const char help_fmt[] =
"scx_interactive: latency-aware sched_ext scheduler.\n"
"\n"
"Usage: %s [-i US] [-b US] [-a N] [-C] [-p] [-m US] [-v]\n"
"\n"
"  -i US   Interactive slice in microseconds (default 2000)\n"
"  -b US   Batch slice in microseconds (default 20000)\n"
"  -a N    Age bound: dispatch batch after N batch slices of waiting;\n"
"          0 disables the age bound (default 4)\n"
"  -C      Disable classification (every task is batch)\n"
"  -p      Enable wakeup preemption of batch tasks\n"
"  -m US   Minimum batch run time before preemption (default 1000)\n"
"  -v      Print libbpf debug messages\n"
"  -h      Display this help and exit\n";

static const char *stat_names[NR_STATS] = {
	"enq_inter", "enq_batch", "promote", "demote", "age_disp", "kicks", "idle_kicks", "slice_kicks",
};

static bool verbose;
static volatile int exit_req;

static int libbpf_print_fn(enum libbpf_print_level level, const char *format, va_list args)
{
	if (level == LIBBPF_DEBUG && !verbose)
		return 0;
	return vfprintf(stderr, format, args);
}

static void sigint_handler(int sig)
{
	exit_req = 1;
}

static void read_stats(struct scx_interactive *skel, __u64 *stats)
{
	int nr_cpus = libbpf_num_possible_cpus();
	__u64 cnts[nr_cpus];
	__u32 idx;

	assert(nr_cpus > 0);
	memset(stats, 0, sizeof(stats[0]) * NR_STATS);

	for (idx = 0; idx < NR_STATS; idx++) {
		int cpu;

		if (bpf_map_lookup_elem(bpf_map__fd(skel->maps.stats), &idx, cnts) < 0)
			continue;
		for (cpu = 0; cpu < nr_cpus; cpu++)
			stats[idx] += cnts[cpu];
	}
}

int main(int argc, char **argv)
{
	struct scx_interactive *skel;
	struct bpf_link *link;
	__u32 opt;
	__u64 ecode;

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, sigint_handler);
	signal(SIGTERM, sigint_handler);
restart:
	optind = 1;
	skel = SCX_OPS_OPEN(interactive_ops, scx_interactive);

	while ((opt = getopt(argc, argv, "i:b:a:Cpm:vh")) != -1) {
		switch (opt) {
		case 'i':
			skel->rodata->interactive_slice_ns = strtoull(optarg, NULL, 0) * 1000;
			break;
		case 'b':
			skel->rodata->batch_slice_ns = strtoull(optarg, NULL, 0) * 1000;
			break;
		case 'a':
			skel->rodata->age_mult = strtoull(optarg, NULL, 0);
			break;
		case 'C':
			skel->rodata->classify_enabled = false;
			break;
		case 'p':
			skel->rodata->preempt_enabled = true;
			break;
		case 'm':
			skel->rodata->preempt_min_ns = strtoull(optarg, NULL, 0) * 1000;
			break;
		case 'v':
			verbose = true;
			break;
		default:
			fprintf(stderr, help_fmt, basename(argv[0]));
			return opt != 'h';
		}
	}

	printf("config: islice_us=%llu bslice_us=%llu age_mult=%llu classify=%d preempt=%d preempt_min_us=%llu\n",
	       (unsigned long long)(skel->rodata->interactive_slice_ns / 1000),
	       (unsigned long long)(skel->rodata->batch_slice_ns / 1000),
	       (unsigned long long)skel->rodata->age_mult,
	       skel->rodata->classify_enabled,
	       skel->rodata->preempt_enabled,
	       (unsigned long long)(skel->rodata->preempt_min_ns / 1000));
	fflush(stdout);

	SCX_OPS_LOAD(skel, interactive_ops, scx_interactive, uei);
	link = SCX_OPS_ATTACH(skel, interactive_ops, scx_interactive);

	while (!exit_req && !UEI_EXITED(skel, uei)) {
		__u64 stats[NR_STATS];
		int i;

		read_stats(skel, stats);
		for (i = 0; i < NR_STATS; i++)
			printf("%s%s=%llu", i ? " " : "", stat_names[i], (unsigned long long)stats[i]);
		printf("\n");
		fflush(stdout);
		sleep(1);
	}

	bpf_link__destroy(link);
	ecode = UEI_REPORT(skel, uei);
	scx_interactive__destroy(skel);

	if (UEI_ECODE_RESTART(ecode))
		goto restart;
	return 0;
}
