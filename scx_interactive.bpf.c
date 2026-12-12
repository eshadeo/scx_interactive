/* SPDX-License-Identifier: GPL-2.0 */
/* Based on scx_simple, Copyright (c) 2022 Meta Platforms, Inc. */

#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

#define INTERACTIVE_DSQ 0
#define BATCH_DSQ       1

#define MIN_OBSERVATIONS         3
#define MIN_INTERACTIVE_SLEEP_NS (1ULL * 1000 * 1000)
#define MAX_CPUS                 64

const volatile u64  interactive_slice_ns = 2ULL * 1000 * 1000;
const volatile u64  batch_slice_ns       = 20ULL * 1000 * 1000;
const volatile u64  age_mult             = 4;
const volatile bool classify_enabled     = true;
const volatile bool preempt_enabled      = false;
const volatile u64  preempt_min_ns       = 1ULL * 1000 * 1000;

UEI_DEFINE(uei);

enum task_class {
	TASK_BATCH = 0,
	TASK_INTERACTIVE = 1,
};

enum stat_idx {
	STAT_ENQ_INTERACTIVE,
	STAT_ENQ_BATCH,
	STAT_PROMOTE,
	STAT_DEMOTE,
	STAT_AGE_DISPATCH,
	STAT_PREEMPT_KICK,
	STAT_IDLE_KICK,
	STAT_SLICE_KICK,
	SI_NR_STATS,
};

struct task_ctx {
	u64 run_start_ns;
	u64 burst_ns;
	u64 sleep_start_ns;
	u64 enq_ns;
	u64 avg_burst_ns;
	u64 avg_sleep_ns;
	u32 observations;
	bool sleeping;
	bool woke_idle;
	u8 class;
};

struct cpu_ctx {
	u64 run_start_ns;
	u64 slice_ns;
	u32 running_batch;
	u32 running;
};

struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctx_stor SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__type(key, u32);
	__type(value, struct cpu_ctx);
	__uint(max_entries, MAX_CPUS);
} cpu_ctx_stor SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(key_size, sizeof(u32));
	__uint(value_size, sizeof(u64));
	__uint(max_entries, SI_NR_STATS);
} stats SEC(".maps");

static __always_inline void stat_inc(u32 idx)
{
	u64 *cnt = bpf_map_lookup_elem(&stats, &idx);

	if (cnt)
		(*cnt)++;
}

static __always_inline void update_ewma(u64 *avg, u64 sample)
{
	if (!*avg)
		*avg = sample;
	else
		*avg = (*avg * 7 + sample) / 8;
}

static __always_inline struct task_ctx *get_task_ctx(struct task_struct *p)
{
	return bpf_task_storage_get(&task_ctx_stor, p, 0, 0);
}

static __always_inline struct cpu_ctx *get_cpu_ctx(s32 cpu)
{
	u32 key = cpu;

	return bpf_map_lookup_elem(&cpu_ctx_stor, &key);
}

static __always_inline void set_class(struct task_ctx *tctx, u8 class)
{
	if (tctx->class == class)
		return;
	tctx->class = class;
	stat_inc(class == TASK_INTERACTIVE ? STAT_PROMOTE : STAT_DEMOTE);
}

static __always_inline void classify_task(struct task_ctx *tctx)
{
	if (tctx->observations < MIN_OBSERVATIONS)
		return;

	if (tctx->class == TASK_BATCH) {
		if (tctx->avg_sleep_ns >= MIN_INTERACTIVE_SLEEP_NS &&
		    tctx->avg_sleep_ns > tctx->avg_burst_ns * 2)
			set_class(tctx, TASK_INTERACTIVE);
	} else {
		if (tctx->avg_burst_ns > tctx->avg_sleep_ns * 2)
			set_class(tctx, TASK_BATCH);
	}
}

static __always_inline void observe_wakeup(struct task_ctx *tctx, u64 now)
{
	if (!tctx->sleeping)
		return;

	tctx->sleeping = false;
	if (tctx->sleep_start_ns && now > tctx->sleep_start_ns) {
		update_ewma(&tctx->avg_sleep_ns, now - tctx->sleep_start_ns);
		tctx->observations++;
		classify_task(tctx);
	}
	tctx->sleep_start_ns = 0;
}

static __always_inline void kick_batch_cpu(struct task_struct *p, u64 now)
{
	s32 cpu, victim = -1;
	u64 best = 0;
	u32 nr = scx_bpf_nr_cpu_ids();

	if (nr > MAX_CPUS)
		nr = MAX_CPUS;

	bpf_for(cpu, 0, nr) {
		struct cpu_ctx *cctx = get_cpu_ctx(cpu);
		u64 ran;

		if (!cctx || !cctx->running_batch || !cctx->run_start_ns)
			continue;
		if (!bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
			continue;
		if (now <= cctx->run_start_ns)
			continue;
		ran = now - cctx->run_start_ns;
		if (ran >= preempt_min_ns && ran > best) {
			best = ran;
			victim = cpu;
		}
	}

	if (victim >= 0) {
		struct cpu_ctx *cctx = get_cpu_ctx(victim);

		if (cctx)
			cctx->running_batch = 0;
		scx_bpf_kick_cpu(victim, SCX_KICK_PREEMPT);
		stat_inc(STAT_PREEMPT_KICK);
	}
}

static __always_inline void kick_idle_cpu(struct task_struct *p)
{
	s32 cpu = scx_bpf_pick_idle_cpu(p->cpus_ptr, 0);

	if (cpu >= 0) {
		scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
		stat_inc(STAT_IDLE_KICK);
	}
}

static __always_inline void enforce_slices(u64 now)
{
	u32 nr = scx_bpf_nr_cpu_ids();
	s32 cpu;

	if (nr > MAX_CPUS)
		nr = MAX_CPUS;

	bpf_for(cpu, 0, nr) {
		struct cpu_ctx *cctx = get_cpu_ctx(cpu);

		if (!cctx || !cctx->running || !cctx->run_start_ns ||
		    now <= cctx->run_start_ns)
			continue;
		if (now - cctx->run_start_ns > cctx->slice_ns) {
			cctx->run_start_ns = now;
			scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
			stat_inc(STAT_SLICE_KICK);
		}
	}
}

s32 BPF_STRUCT_OPS(interactive_select_cpu, struct task_struct *p,
		   s32 prev_cpu, u64 wake_flags)
{
	struct task_ctx *tctx = get_task_ctx(p);
	bool is_idle = false;
	s32 cpu;

	cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
	if (tctx)
		tctx->woke_idle = is_idle;
	return cpu;
}

void BPF_STRUCT_OPS(interactive_enqueue, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = get_task_ctx(p);
	u64 now = scx_bpf_now();

	if (!tctx) {
		scx_bpf_dsq_insert(p, BATCH_DSQ, batch_slice_ns, enq_flags);
		kick_idle_cpu(p);
		return;
	}

	observe_wakeup(tctx, now);
	tctx->enq_ns = now;

	if (classify_enabled && tctx->class == TASK_INTERACTIVE) {
		stat_inc(STAT_ENQ_INTERACTIVE);
		scx_bpf_dsq_insert(p, INTERACTIVE_DSQ, interactive_slice_ns,
				   enq_flags);
		if (preempt_enabled && (enq_flags & SCX_ENQ_WAKEUP) &&
		    !tctx->woke_idle)
			kick_batch_cpu(p, now);
	} else {
		stat_inc(STAT_ENQ_BATCH);
		scx_bpf_dsq_insert(p, BATCH_DSQ, batch_slice_ns, enq_flags);
	}
	tctx->woke_idle = false;
	kick_idle_cpu(p);
	enforce_slices(now);
}

static __always_inline bool batch_overdue(u64 now)
{
	struct task_struct *p;
	struct task_ctx *tctx;

	if (!age_mult)
		return false;

	p = __COMPAT_scx_bpf_dsq_peek(BATCH_DSQ);
	if (!p)
		return false;
	tctx = get_task_ctx(p);
	if (!tctx || !tctx->enq_ns || now <= tctx->enq_ns)
		return false;
	return now - tctx->enq_ns > age_mult * batch_slice_ns;
}

void BPF_STRUCT_OPS(interactive_dispatch, s32 cpu, struct task_struct *prev)
{
	if (batch_overdue(scx_bpf_now()) &&
	    scx_bpf_dsq_move_to_local(BATCH_DSQ)) {
		stat_inc(STAT_AGE_DISPATCH);
		return;
	}

	if (scx_bpf_dsq_move_to_local(INTERACTIVE_DSQ))
		return;

	scx_bpf_dsq_move_to_local(BATCH_DSQ);
}

void BPF_STRUCT_OPS(interactive_running, struct task_struct *p)
{
	struct task_ctx *tctx = get_task_ctx(p);
	struct cpu_ctx *cctx = get_cpu_ctx(bpf_get_smp_processor_id());
	u64 now = scx_bpf_now();

	if (tctx) {

		observe_wakeup(tctx, now);
		tctx->run_start_ns = now;
	}
	if (cctx) {
		cctx->run_start_ns = now;
		cctx->slice_ns = p->scx.slice;
		cctx->running = 1;
		cctx->running_batch =
			!tctx || !classify_enabled || tctx->class == TASK_BATCH;
	}
}

void BPF_STRUCT_OPS(interactive_stopping, struct task_struct *p, bool runnable)
{
	struct task_ctx *tctx = get_task_ctx(p);
	struct cpu_ctx *cctx = get_cpu_ctx(bpf_get_smp_processor_id());
	u64 now = scx_bpf_now();

	if (cctx) {
		cctx->running_batch = 0;
		cctx->running = 0;
	}
	if (!tctx)
		return;

	if (tctx->run_start_ns && now > tctx->run_start_ns)
		tctx->burst_ns += now - tctx->run_start_ns;
	tctx->run_start_ns = 0;

	if (runnable) {

		if (tctx->class == TASK_INTERACTIVE &&
		    tctx->burst_ns > tctx->avg_sleep_ns * 2)
			set_class(tctx, TASK_BATCH);
		return;
	}

	update_ewma(&tctx->avg_burst_ns, tctx->burst_ns);
	tctx->burst_ns = 0;
	tctx->sleeping = true;
	tctx->sleep_start_ns = now;
}

s32 BPF_STRUCT_OPS(interactive_init_task, struct task_struct *p,
		   struct scx_init_task_args *args)
{
	struct task_ctx *tctx;

	tctx = bpf_task_storage_get(&task_ctx_stor, p, 0,
				    BPF_LOCAL_STORAGE_GET_F_CREATE);
	if (!tctx)
		return -ENOMEM;

	tctx->class = TASK_BATCH;
	return 0;
}

s32 BPF_STRUCT_OPS_SLEEPABLE(interactive_init)
{
	s32 ret;

	bpf_printk("scx_interactive: init (islice=%llu bslice=%llu age=%llu)",
		   interactive_slice_ns, batch_slice_ns, age_mult);

	ret = scx_bpf_create_dsq(INTERACTIVE_DSQ, -1);
	if (ret)
		return ret;

	return scx_bpf_create_dsq(BATCH_DSQ, -1);
}

void BPF_STRUCT_OPS(interactive_exit, struct scx_exit_info *ei)
{
	UEI_RECORD(uei, ei);
}

SCX_OPS_DEFINE(interactive_ops,
	       .select_cpu		= (void *)interactive_select_cpu,
	       .enqueue			= (void *)interactive_enqueue,
	       .dispatch		= (void *)interactive_dispatch,
	       .running			= (void *)interactive_running,
	       .stopping		= (void *)interactive_stopping,
	       .init_task		= (void *)interactive_init_task,
	       .init			= (void *)interactive_init,
	       .exit			= (void *)interactive_exit,
	       .name			= "scx_interactive");
