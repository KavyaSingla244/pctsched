/* SPDX-License-Identifier: GPL-2.0 */
/*
 * pctsched, Phase 1: single-CPU pinned FIFO scheduler.
 *
 * Every SCHED_EXT task (only the target program, thanks to partial-switch
 * mode) runs on one CPU, cfg.target_cpu, so at most one target thread runs at
 * a time and this scheduler alone decides which. Each thread gets a logical
 * thread ID in the order it enters SCHED_EXT, which, unlike the kernel TID, is
 * the same across runs when the schedule is the same.
 *
 * Phase 3 replaces the FIFO queue with PCT priorities; Phase 2 streams the
 * running/stopping events counted here into a ring buffer.
 */
#include "scx_common.h"
#include "pct_shared.h"

char _license[] SEC("license") = "GPL";

#define PCT_DSQ 0

const volatile struct pct_config cfg = {
	.target_cpu = 0,
	.slice_ns = 5ULL * 1000 * 1000,
};

struct pct_stats stats;	/* zero-initialised, so it lands in .bss */

struct task_ctx {
	s64 ltid;		/* -1 until the task enters SCHED_EXT */
	u64 run_start_ns;
};

struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctxs SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, PCT_MAX_THREADS);
	__type(key, u32);
	__type(value, struct pct_thread_info);
} thread_info SEC(".maps");

static struct task_ctx *lookup_ctx(struct task_struct *p)
{
	struct task_ctx *tctx = bpf_task_storage_get(&task_ctxs, p, 0, 0);

	if (!tctx)
		__sync_fetch_and_add(&stats.nr_no_ctx, 1);
	return tctx;
}

static struct pct_thread_info *lookup_info(struct task_ctx *tctx)
{
	u32 key;

	if (tctx->ltid < 0 || tctx->ltid >= PCT_MAX_THREADS)
		return NULL;
	key = tctx->ltid;
	return bpf_map_lookup_elem(&thread_info, &key);
}

s32 BPF_STRUCT_OPS(pct_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	/* The launcher pins the target's affinity to this CPU too. */
	return cfg.target_cpu;
}

void BPF_STRUCT_OPS(pct_enqueue, struct task_struct *p, u64 enq_flags)
{
	__sync_fetch_and_add(&stats.nr_enqueued, 1);
	scx_bpf_dsq_insert(p, PCT_DSQ, cfg.slice_ns, enq_flags);
	/* Wake the target CPU if it is idle so it runs ops.dispatch(). */
	scx_bpf_kick_cpu(cfg.target_cpu, SCX_KICK_IDLE);
}

void BPF_STRUCT_OPS(pct_dispatch, s32 cpu, struct task_struct *prev)
{
	if (cpu != cfg.target_cpu)
		return;
	if (scx_bpf_dsq_move_to_local(PCT_DSQ))
		__sync_fetch_and_add(&stats.nr_dispatched, 1);
}

void BPF_STRUCT_OPS(pct_running, struct task_struct *p)
{
	struct pct_thread_info *info;
	struct task_ctx *tctx;

	__sync_fetch_and_add(&stats.nr_runs, 1);
	if (bpf_get_smp_processor_id() != cfg.target_cpu)
		__sync_fetch_and_add(&stats.nr_wrong_cpu, 1);

	tctx = lookup_ctx(p);
	if (!tctx)
		return;
	tctx->run_start_ns = bpf_ktime_get_ns();

	/* Single CPU: only one target thread runs at a time, no race here. */
	if (stats.last_ltid1 != tctx->ltid + 1) {
		if (stats.last_ltid1)
			stats.nr_switches++;
		stats.last_ltid1 = tctx->ltid + 1;
	}

	info = lookup_info(tctx);
	if (info)
		info->nr_runs++;
}

void BPF_STRUCT_OPS(pct_stopping, struct task_struct *p, bool runnable)
{
	struct pct_thread_info *info;
	struct task_ctx *tctx;

	tctx = lookup_ctx(p);
	if (!tctx)
		return;
	info = lookup_info(tctx);
	if (!info)
		return;
	if (tctx->run_start_ns)
		info->runtime_ns += bpf_ktime_get_ns() - tctx->run_start_ns;
	if (runnable)
		info->nr_preempted++;
}

/*
 * Called for every task in the system when the scheduler loads, and for every
 * new task afterwards, even in partial-switch mode. Allocate storage here so
 * the hot paths never allocate.
 */
s32 BPF_STRUCT_OPS(pct_init_task, struct task_struct *p,
			     struct scx_init_task_args *args)
{
	struct task_ctx *tctx;

	tctx = bpf_task_storage_get(&task_ctxs, p, 0,
				   BPF_LOCAL_STORAGE_GET_F_CREATE);
	if (!tctx)
		return -12; /* -ENOMEM */
	tctx->ltid = -1;
	return 0;
}

/* Called only when a task actually enters SCHED_EXT: a target thread. */
void BPF_STRUCT_OPS(pct_enable, struct task_struct *p)
{
	struct pct_thread_info *info;
	struct task_ctx *tctx;
	u64 ltid;

	tctx = lookup_ctx(p);
	if (!tctx)
		return;
	ltid = __sync_fetch_and_add(&stats.nr_threads, 1);
	tctx->ltid = ltid;
	tctx->run_start_ns = 0;

	info = lookup_info(tctx);
	if (!info) {
		__sync_fetch_and_add(&stats.nr_untracked, 1);
		return;
	}
	info->tid = p->pid;
	info->tgid = p->tgid;
}

s32 BPF_STRUCT_OPS_SLEEPABLE(pct_init)
{
	return scx_bpf_create_dsq(PCT_DSQ, -1);
}

void BPF_STRUCT_OPS(pct_exit, struct scx_exit_info *ei)
{
	stats.exit.kind = BPF_CORE_READ(ei, kind);
	stats.exit.exit_code = BPF_CORE_READ(ei, exit_code);
	bpf_probe_read_kernel_str(stats.exit.reason, sizeof(stats.exit.reason),
				  BPF_CORE_READ(ei, reason));
	bpf_probe_read_kernel_str(stats.exit.msg, sizeof(stats.exit.msg),
				  BPF_CORE_READ(ei, msg));
}

SEC(".struct_ops.link")
struct sched_ext_ops pct_ops = {
	.select_cpu	= (void *)pct_select_cpu,
	.enqueue	= (void *)pct_enqueue,
	.dispatch	= (void *)pct_dispatch,
	.running	= (void *)pct_running,
	.stopping	= (void *)pct_stopping,
	.init_task	= (void *)pct_init_task,
	.enable		= (void *)pct_enable,
	.init		= (void *)pct_init,
	.exit		= (void *)pct_exit,
	.flags		= SCX_OPS_SWITCH_PARTIAL,
	.timeout_ms	= 5000,
	.name		= "pctsched",
};
