/* SPDX-License-Identifier: GPL-2.0 */
/*
 * pctsched: single-CPU pinned scheduler with a flight recorder.
 *
 * Phase 1: every SCHED_EXT task (only the target program, thanks to
 * partial-switch mode) runs on one CPU, cfg.target_cpu, so at most one target
 * thread runs at a time and this scheduler alone decides which. Each thread
 * gets a logical thread ID (ltid) in the order it enters SCHED_EXT, which,
 * unlike the kernel TID, is the same across runs when the schedule is.
 *
 * Phase 2: every scheduling decision and every futex() call of a target thread
 * is streamed to userspace through a BPF ring buffer, in one total order
 * (`seq`). Records are submitted without wakeups; the supervisor polls on
 * another CPU so tracing never wakes anything on the target CPU.
 *
 * Phase 3 replaces the FIFO queue with PCT priorities.
 */
#include "scx_common.h"
#include "pct_shared.h"

char _license[] SEC("license") = "GPL";

#define PCT_DSQ 0

#if defined(__TARGET_ARCH_x86)
#define SYS_FUTEX_NR 202
#else
#error "futex tracing is only wired up for x86_64 so far"
#endif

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

/* Size is overridden by userspace before load (--ringbuf-mb). */
struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, PCT_RINGBUF_DEFAULT_MB * 1024 * 1024);
} events SEC(".maps");

/* ---- helpers ---- */

static __always_inline void emit(u16 type, s64 ltid, s32 tid, u64 arg0, u64 arg1)
{
	struct pct_event *e;

	e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
	if (!e) {
		__sync_fetch_and_add(&stats.nr_dropped, 1);
		return;
	}
	e->seq = __sync_fetch_and_add(&stats.nr_events, 1);
	e->ts_ns = bpf_ktime_get_ns();
	e->arg0 = arg0;
	e->arg1 = arg1;
	e->ltid = ltid;
	e->tid = tid;
	e->type = type;
	e->cpu = bpf_get_smp_processor_id();
	e->_pad = 0;
	bpf_ringbuf_submit(e, BPF_RB_NO_WAKEUP);
}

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

/* ---- scheduling ---- */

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

void BPF_STRUCT_OPS(pct_runnable, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = lookup_ctx(p);

	if (tctx)
		emit(PCT_EV_WAKEUP, tctx->ltid, p->pid, enq_flags, 0);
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
	emit(PCT_EV_RUNNING, tctx->ltid, p->pid, 0, 0);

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
	emit(PCT_EV_STOPPING, tctx->ltid, p->pid, runnable, 0);

	info = lookup_info(tctx);
	if (!info)
		return;
	if (tctx->run_start_ns)
		info->runtime_ns += bpf_ktime_get_ns() - tctx->run_start_ns;
	if (runnable)
		info->nr_preempted++;
}

void BPF_STRUCT_OPS(pct_quiescent, struct task_struct *p, u64 deq_flags)
{
	struct task_ctx *tctx = lookup_ctx(p);

	if (tctx)
		emit(PCT_EV_BLOCK, tctx->ltid, p->pid, deq_flags, 0);
}

/* ---- task lifecycle ---- */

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
	emit(PCT_EV_CREATE, ltid, p->pid, p->tgid, 0);

	info = lookup_info(tctx);
	if (!info) {
		__sync_fetch_and_add(&stats.nr_untracked, 1);
		return;
	}
	info->tid = p->pid;
	info->tgid = p->tgid;
}

void BPF_STRUCT_OPS(pct_disable, struct task_struct *p)
{
	struct task_ctx *tctx = lookup_ctx(p);

	if (tctx) {
		emit(PCT_EV_EXIT, tctx->ltid, p->pid, 0, 0);
		tctx->ltid = -1;
	}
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

/* ---- futex tracing (synchronisation boundaries) ---- */

/*
 * Raw syscall tracepoints fire for every syscall on the machine, so filter on
 * the syscall number first (cheap) and only then look up task storage. Only
 * *contended* lock operations reach futex(): an uncontended pthread mutex is
 * a pure userspace atomic and is invisible here.
 */
static __always_inline struct task_ctx *current_target(void)
{
	struct task_struct *cur = bpf_get_current_task_btf();
	struct task_ctx *tctx = bpf_task_storage_get(&task_ctxs, cur, 0, 0);

	if (!tctx || tctx->ltid < 0)
		return NULL;
	return tctx;
}

SEC("tp_btf/sys_enter")
int BPF_PROG(on_sys_enter, struct pt_regs *regs, long id)
{
	struct task_ctx *tctx;

	if (id != SYS_FUTEX_NR)
		return 0;
	tctx = current_target();
	if (!tctx)
		return 0;
	emit(PCT_EV_FUTEX_ENTER, tctx->ltid, bpf_get_current_pid_tgid() & 0xffffffff,
	     BPF_CORE_READ(regs, di), BPF_CORE_READ(regs, si));
	return 0;
}

SEC("tp_btf/sys_exit")
int BPF_PROG(on_sys_exit, struct pt_regs *regs, long ret)
{
	struct task_ctx *tctx;

	if (BPF_CORE_READ(regs, orig_ax) != SYS_FUTEX_NR)
		return 0;
	tctx = current_target();
	if (!tctx)
		return 0;
	emit(PCT_EV_FUTEX_EXIT, tctx->ltid, bpf_get_current_pid_tgid() & 0xffffffff,
	     (u64)ret, 0);
	return 0;
}

SEC(".struct_ops.link")
struct sched_ext_ops pct_ops = {
	.select_cpu	= (void *)pct_select_cpu,
	.enqueue	= (void *)pct_enqueue,
	.dispatch	= (void *)pct_dispatch,
	.runnable	= (void *)pct_runnable,
	.running	= (void *)pct_running,
	.stopping	= (void *)pct_stopping,
	.quiescent	= (void *)pct_quiescent,
	.init_task	= (void *)pct_init_task,
	.enable		= (void *)pct_enable,
	.disable	= (void *)pct_disable,
	.init		= (void *)pct_init,
	.exit		= (void *)pct_exit,
	.flags		= SCX_OPS_SWITCH_PARTIAL,
	.timeout_ms	= 5000,
	.name		= "pctsched",
};
