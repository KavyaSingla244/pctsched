/* SPDX-License-Identifier: GPL-2.0 */
/*
 * pctsched: single-CPU PCT-style scheduler with a flight recorder.
 *
 * Phase 1: every SCHED_EXT task (only the target program, thanks to
 * partial-switch mode) runs on one CPU, cfg.target_cpu, so at most one target
 * thread runs at a time and this scheduler alone decides which. Each thread
 * gets a logical thread ID (ltid) in the order it enters SCHED_EXT.
 *
 * Phase 2: every scheduling decision and futex() call of a target thread is
 * streamed to userspace through a ring buffer, in one total order (`seq`).
 *
 * Phase 3 (PCT, Burckhardt et al. ASPLOS'10, adapted):
 *  - Each thread gets a random priority from a seeded PRNG when it starts;
 *    the highest-priority runnable thread always runs (strict priority).
 *  - A *step* is a point where a change point may land: a target thread
 *    entering a syscall, creating a thread, the preemption timer firing
 *    while a target thread runs, or (--instr-period) every P user-mode
 *    instructions it retires; counted only while at least two target
 *    threads are alive. The
 *    timer fires at random sub-tick intervals, so steps also fall in pure
 *    userspace code between syscalls.
 *  - Userspace picks depth-1 change-point steps per run. When step number
 *    change_points[i] is reached, the running thread drops to priority
 *    depth-1-i (below every initial priority) and is preempted.
 *  - Starvation guard: a thread that has run for starve_ns while others wait
 *    is demoted to the lowest priority, so busy-wait loops cannot livelock
 *    the CPU. Short bursts escape that test (threads that keep handing the
 *    CPU to each other, each blocking before starve_ns), so the guard also
 *    demotes whoever runs while any queued thread has *waited* starve_ns.
 *    Either way the sched_ext watchdog (runnable but not run for 5 s) never
 *    fires.
 *
 * Deviation from textbook PCT: steps are syscalls and timer ticks, not
 * individual instructions, and the timer is wall-clock based, so the
 * probabilistic bound holds over this coarser step model only.
 *
 * Phase 6 (multi-core): with cfg.nr_cpus > 1 the target runs on a set of
 * CPUs that all pull from one priority-ordered DSQ, so the nr_cpus
 * highest-priority runnable threads run in parallel. A higher-priority
 * wakeup preempts the CPU running the lowest-priority target thread; a change
 * point kicks the CPU of the thread it demotes. Real parallelism makes runs
 * nondeterministic and PCT's bound no longer applies; what it adds is the
 * overlap that single-CPU scheduling cannot create. With nr_cpus == 1 this
 * is exactly the single-CPU scheduler.
 */
#include "scx_common.h"
#include "pct_shared.h"

char _license[] SEC("license") = "GPL";

#define PCT_DSQ 0
#define SCHED_EXT_POLICY 7
#define CLOCK_MONOTONIC 1

#if defined(__TARGET_ARCH_x86)
#define SYS_FUTEX_NR 202
#else
#error "futex tracing is only wired up for x86_64 so far"
#endif

const volatile struct pct_config cfg = {
	.target_cpu = 0,
	.nr_cpus = 1,
	.depth = 0,
	.slice_ns = 5ULL * 1000 * 1000,
	.preempt_ns = 0,
	.starve_ns = 20ULL * 1000 * 1000,
};

struct pct_stats stats;	/* zero-initialised, so it lands in .bss */

struct task_ctx {
	s64 ltid;		/* -1 unless the task is a live target thread */
	u64 run_start_ns;
	u64 wait_since_ns;	/* queued since then without running; 0 = not waiting */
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

/*
 * Events emitted from the instruction-counter NMI go to their own ring: an
 * NMI that interrupts a reserve/commit on `events` on the same CPU would fail
 * the ring's trylock and drop the event. Only the target CPU's counter writes
 * here and NMIs don't nest, so this ring is never contended. Userspace merges
 * both rings by seq.
 */
struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 256 * 1024);
} nmi_events SEC(".maps");

struct timer_elem {
	struct bpf_timer timer;
};

struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, 1);
	__type(key, u32);
	__type(value, struct timer_elem);
} preempt_timer SEC(".maps");

/* ---- helpers ---- */

static __always_inline u64 xorshift64(u64 *state)
{
	u64 x = *state;

	if (!x)
		x = 0x9E3779B97F4A7C15ULL;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	*state = x;
	return x;
}

static __always_inline void emit_from(bool nmi, u16 type, s64 ltid, s32 tid, u64 arg0, u64 arg1)
{
	struct pct_event *e;

	if (nmi)
		e = bpf_ringbuf_reserve(&nmi_events, sizeof(*e), 0);
	else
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

static __always_inline void emit(u16 type, s64 ltid, s32 tid, u64 arg0, u64 arg1)
{
	emit_from(false, type, ltid, tid, arg0, arg1);
}

static struct task_ctx *lookup_ctx(struct task_struct *p)
{
	struct task_ctx *tctx = bpf_task_storage_get(&task_ctxs, p, 0, 0);

	if (!tctx)
		__sync_fetch_and_add(&stats.nr_no_ctx, 1);
	return tctx;
}

static struct pct_thread_info *info_of(s64 ltid)
{
	u32 key;

	if (ltid < 0 || ltid >= PCT_MAX_THREADS)
		return NULL;
	key = ltid;
	return bpf_map_lookup_elem(&thread_info, &key);
}

static u64 prio_of(s64 ltid)
{
	struct pct_thread_info *info = info_of(ltid);

	return info ? info->prio : PCT_PRIO_INITIAL_MIN;
}

/* Index of `cpu` in cfg.cpus, or -1 if it is not a target CPU. */
static __always_inline s32 cpu_slot(s32 cpu)
{
	u32 i;

	for (i = 0; i < PCT_MAX_CPUS; i++) {
		if (i >= cfg.nr_cpus)
			break;
		if (cfg.cpus[i] == (u32)cpu)
			return i;
	}
	return -1;
}

/* Target thread running in a slot, or -1. */
static __always_inline s64 slot_cur(s32 slot)
{
	if (slot < 0 || slot >= PCT_MAX_CPUS)
		return -1;
	return stats.cur_ltid1[slot & (PCT_MAX_CPUS - 1)] - 1;
}

static __always_inline void slot_set_cur(s32 slot, s64 ltid1)
{
	if (slot >= 0 && slot < PCT_MAX_CPUS)
		stats.cur_ltid1[slot & (PCT_MAX_CPUS - 1)] = ltid1;
}

static __always_inline s32 slot_cpu(s32 slot)
{
	if (slot < 0 || slot >= PCT_MAX_CPUS)
		return cfg.target_cpu;
	return cfg.cpus[slot & (PCT_MAX_CPUS - 1)];
}

static void set_prio_from(bool nmi, s64 ltid, u64 prio, u32 reason, u64 step)
{
	struct pct_thread_info *info = info_of(ltid);

	if (!info)
		return;
	info->prio = prio;
	emit_from(nmi, PCT_EV_PRIO, ltid, info->tid, prio, PCT_PRIO_ARG(reason, step));
}

static void set_prio(s64 ltid, u64 prio, u32 reason, u64 step)
{
	set_prio_from(false, ltid, prio, reason, step);
}

/*
 * Count one PCT step for thread `ltid` and apply a change point if this step
 * is one. Called from the syscall tracepoint (on the target CPU) and from the
 * preemption timer (any CPU), hence the atomic step counter.
 */
static void take_step(s64 ltid, u32 source, s32 cpu)
{
	u32 n = stats.ctl.nr_change_points;
	u64 step;
	int i;

	/*
	 * While only one target thread is alive (exec, dynamic loading, setup
	 * before the first pthread_create), no priority change can produce a
	 * different interleaving, so those points are not steps. Without this,
	 * most change points land in program startup.
	 */
	if (stats.nr_live < 2) {
		__sync_fetch_and_add(&stats.nr_serial_points, 1);
		return;
	}
	step = __sync_fetch_and_add(&stats.nr_steps, 1) + 1;

	if (source == PCT_STEP_TIMER)
		__sync_fetch_and_add(&stats.nr_timer_steps, 1);
	else if (source == PCT_STEP_CREATE)
		__sync_fetch_and_add(&stats.nr_create_steps, 1);
	else if (source == PCT_STEP_INSTR)
		__sync_fetch_and_add(&stats.nr_instr_steps, 1);
	else
		__sync_fetch_and_add(&stats.nr_syscall_steps, 1);

	if (cfg.depth < 2)
		return;
	for (i = 0; i < PCT_MAX_CHANGE_POINTS; i++) {
		if (i >= n)
			break;
		if (stats.ctl.change_points[i] != step)
			continue;
		/* i-th change point: drop below everything set before it. */
		set_prio_from(source == PCT_STEP_INSTR, ltid, cfg.depth - 1 - i,
			      PCT_PRIO_R_CHANGE_POINT, step);
		__sync_fetch_and_add(&stats.nr_change_points_hit, 1);
		scx_bpf_kick_cpu(cpu, SCX_KICK_PREEMPT);
		break;
	}
}

/* ---- scheduling ---- */

s32 BPF_STRUCT_OPS(pct_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	u32 i;

	/*
	 * The launcher pins the target's affinity to the target CPUs. Which one
	 * the wakeup lands on matters little (every target CPU pulls from the
	 * shared DSQ); prefer a target CPU with no target thread running.
	 */
	if (cfg.nr_cpus <= 1)
		return cfg.target_cpu;
	for (i = 0; i < PCT_MAX_CPUS; i++) {
		if (i >= cfg.nr_cpus)
			break;
		if (slot_cur(i) < 0)
			return cfg.cpus[i];
	}
	return cpu_slot(prev_cpu) >= 0 ? prev_cpu : cfg.target_cpu;
}

void BPF_STRUCT_OPS(pct_enqueue, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = lookup_ctx(p);
	s64 ltid = tctx ? tctx->ltid : -1;
	u64 vtime, prio, lowest = ~0ULL;
	s32 victim = -1;
	u32 i;

	__sync_fetch_and_add(&stats.nr_enqueued, 1);
	if (tctx && !tctx->wait_since_ns)
		tctx->wait_since_ns = bpf_ktime_get_ns();

	if (cfg.depth == 0) {
		/* FIFO: order of enqueueing. */
		vtime = __sync_fetch_and_add(&stats.fifo_seq, 1);
		scx_bpf_dsq_insert_vtime(p, PCT_DSQ, cfg.slice_ns, vtime, enq_flags);
		for (i = 0; i < PCT_MAX_CPUS; i++) {
			if (i >= cfg.nr_cpus)
				break;
			if (slot_cur(i) < 0) {
				scx_bpf_kick_cpu(cfg.cpus[i], SCX_KICK_IDLE);
				break;
			}
		}
		return;
	}

	/* Lower vtime dispatches first, so invert the priority. */
	prio = prio_of(ltid);
	vtime = (1ULL << 32) - prio;
	scx_bpf_dsq_insert_vtime(p, PCT_DSQ, cfg.slice_ns, vtime, enq_flags);

	/*
	 * Strict priority over the CPU set: a target CPU with no target thread
	 * just needs waking; otherwise a higher-priority wakeup preempts the
	 * lowest-priority runner.
	 */
	for (i = 0; i < PCT_MAX_CPUS; i++) {
		s64 cur;
		u64 cp;

		if (i >= cfg.nr_cpus)
			break;
		cur = slot_cur(i);
		if (cur < 0) {
			scx_bpf_kick_cpu(cfg.cpus[i], SCX_KICK_IDLE);
			return;
		}
		if (cur == ltid)
			continue;
		cp = prio_of(cur);
		if (cp < lowest) {
			lowest = cp;
			victim = i;
		}
	}
	if (victim >= 0 && prio > lowest) {
		__sync_fetch_and_add(&stats.nr_wakeup_preempts, 1);
		scx_bpf_kick_cpu(slot_cpu(victim), SCX_KICK_PREEMPT);
	}
}

void BPF_STRUCT_OPS(pct_dispatch, s32 cpu, struct task_struct *prev)
{
	struct task_ctx *pctx, *hctx;
	struct task_struct *head;

	if (cpu_slot(cpu) < 0)
		return;

	/*
	 * Strict priority. ops.dispatch() also runs when the current thread's
	 * slice runs out while it is still runnable; it is not in the DSQ then,
	 * so moving the DSQ head would hand the CPU to a *lower*-priority thread.
	 * Keep prev instead unless the head outranks it. Equal priorities
	 * (starved threads) take turns, so the head wins ties.
	 */
	if (cfg.depth > 0 && prev && (prev->scx.flags & SCX_TASK_QUEUED)) {
		pctx = bpf_task_storage_get(&task_ctxs, prev, 0, 0);
		head = scx_bpf_dsq_peek(PCT_DSQ);
		if (pctx && pctx->ltid >= 0) {
			s64 hl = -1;

			if (head) {
				hctx = bpf_task_storage_get(&task_ctxs, head, 0, 0);
				hl = hctx ? hctx->ltid : -1;
			}
			if (!head || prio_of(pctx->ltid) > prio_of(hl)) {
				scx_bpf_task_set_slice(prev, cfg.slice_ns);
				__sync_fetch_and_add(&stats.nr_kept_prev, 1);
				return;
			}
		}
	}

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

	s32 slot = cpu_slot(bpf_get_smp_processor_id());
	u32 i;

	__sync_fetch_and_add(&stats.nr_runs, 1);
	if (slot < 0)
		__sync_fetch_and_add(&stats.nr_wrong_cpu, 1);

	tctx = lookup_ctx(p);
	if (!tctx)
		return;
	tctx->run_start_ns = bpf_ktime_get_ns();
	tctx->wait_since_ns = 0;
	emit(PCT_EV_RUNNING, tctx->ltid, p->pid, 0, 0);
	if (slot < 0 || slot >= PCT_MAX_CPUS)
		return;
	slot_set_cur(slot, tctx->ltid + 1);

	/* Another target CPU running a target thread right now: true overlap. */
	for (i = 0; i < PCT_MAX_CPUS; i++) {
		if (i >= cfg.nr_cpus)
			break;
		if (i != (u32)slot && slot_cur(i) >= 0) {
			__sync_fetch_and_add(&stats.nr_parallel, 1);
			break;
		}
	}

	/* Each slot is only written from its own CPU, so no race here. */
	if (stats.last_ltid1[slot & (PCT_MAX_CPUS - 1)] != tctx->ltid + 1) {
		if (stats.last_ltid1[slot & (PCT_MAX_CPUS - 1)])
			__sync_fetch_and_add(&stats.nr_switches, 1);
		stats.last_ltid1[slot & (PCT_MAX_CPUS - 1)] = tctx->ltid + 1;
	}

	info = info_of(tctx->ltid);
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
	{
		s32 slot = cpu_slot(bpf_get_smp_processor_id());

		if (slot_cur(slot) == tctx->ltid)
			slot_set_cur(slot, 0);
	}
	emit(PCT_EV_STOPPING, tctx->ltid, p->pid, runnable, 0);

	info = info_of(tctx->ltid);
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

	if (tctx) {
		tctx->wait_since_ns = 0;
		emit(PCT_EV_BLOCK, tctx->ltid, p->pid, deq_flags, 0);
	}
}

/* True if some thread in the shared DSQ has waited at least starve_ns. */
static bool queued_thread_aged(u64 now)
{
	struct bpf_iter_scx_dsq it;
	struct task_struct *q;
	struct task_ctx *qctx;
	bool aged = false;
	u32 n = 0;

	if (bpf_iter_scx_dsq_new(&it, PCT_DSQ, 0) == 0) {
		while ((q = bpf_iter_scx_dsq_next(&it))) {
			if (++n > PCT_MAX_THREADS)
				break;
			qctx = bpf_task_storage_get(&task_ctxs, q, 0, 0);
			if (qctx && qctx->wait_since_ns &&
			    now - qctx->wait_since_ns >= cfg.starve_ns) {
				aged = true;
				break;
			}
		}
	}
	bpf_iter_scx_dsq_destroy(&it);
	return aged;
}

/*
 * Starvation guard. Strict priorities livelock if a high-priority thread
 * busy-waits for a lower one, and starve a low-priority thread forever if
 * higher ones keep taking turns in short bursts. Drop the runner to the
 * lowest priority (threads already there round-robin) and end its slice
 * when it has held the CPU for starve_ns while others are queued (a hog), or
 * when any queued thread has waited starve_ns (aging). Under aging every
 * thread that outranks the waiter is demoted at its next tick, so the
 * waiter runs within roughly starve_ns plus one tick per such thread.
 */
void BPF_STRUCT_OPS(pct_tick, struct task_struct *p)
{
	struct task_ctx *tctx;
	bool hog, aged = false;
	u64 now;

	if (cfg.depth == 0 || !cfg.starve_ns)
		return;
	tctx = lookup_ctx(p);
	if (!tctx || tctx->ltid < 0)
		return;
	if (scx_bpf_dsq_nr_queued(PCT_DSQ) <= 0)
		return;
	now = bpf_ktime_get_ns();
	hog = tctx->run_start_ns && now - tctx->run_start_ns >= cfg.starve_ns;
	if (!hog) {
		aged = queued_thread_aged(now);
		if (!aged)
			return;
	}
	if (prio_of(tctx->ltid) != PCT_PRIO_STARVED) {
		set_prio(tctx->ltid, PCT_PRIO_STARVED, PCT_PRIO_R_STARVED, stats.nr_steps);
		__sync_fetch_and_add(&stats.nr_starved, 1);
		if (aged)
			__sync_fetch_and_add(&stats.nr_aged, 1);
	}
	scx_bpf_task_set_slice(p, 0);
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
	u64 ltid, prio;

	tctx = lookup_ctx(p);
	if (!tctx)
		return;
	ltid = __sync_fetch_and_add(&stats.nr_threads, 1);
	__sync_fetch_and_add(&stats.nr_live, 1);
	tctx->ltid = ltid;
	tctx->run_start_ns = 0;
	emit(PCT_EV_CREATE, ltid, p->pid, p->tgid, 0);

	info = info_of(ltid);
	if (!info) {
		__sync_fetch_and_add(&stats.nr_untracked, 1);
		return;
	}
	info->tid = p->pid;
	info->tgid = p->tgid;

	/*
	 * Threads start in a fixed order on one CPU, so drawing from the seeded
	 * PRNG here gives the same priorities for the same seed.
	 */
	prio = PCT_PRIO_INITIAL_MIN;
	if (cfg.depth > 0)
		prio += xorshift64(&stats.ctl.rng_prio) %
			((1ULL << 31) - PCT_PRIO_INITIAL_MIN);
	set_prio(ltid, prio, PCT_PRIO_R_INITIAL, stats.nr_steps);

	/*
	 * Thread creation is a step for the creator. pthread_create's clone()
	 * syscall is entered while the new thread does not exist yet, so with
	 * fewer than two live threads that syscall step is skipped; this is the
	 * point where demoting the creator lets the new thread run first (the
	 * classic use-before-initialisation order violation). ops.enable() runs
	 * in the parent's context during fork.
	 */
	if (cfg.depth > 0) {
		struct task_ctx *parent = bpf_task_storage_get(&task_ctxs,
				bpf_get_current_task_btf(), 0, 0);

		if (parent && parent->ltid >= 0 && parent->ltid != (s64)ltid)
			take_step(parent->ltid, PCT_STEP_CREATE, bpf_get_smp_processor_id());
	}
}

void BPF_STRUCT_OPS(pct_disable, struct task_struct *p)
{
	struct task_ctx *tctx = lookup_ctx(p);

	if (tctx && tctx->ltid >= 0) {
		__sync_fetch_and_sub(&stats.nr_live, 1);
		emit(PCT_EV_EXIT, tctx->ltid, p->pid, 0, 0);
		for (u32 i = 0; i < PCT_MAX_CPUS; i++) {
			if (i >= cfg.nr_cpus)
				break;
			if (slot_cur(i) == tctx->ltid)
				slot_set_cur(i, 0);
		}
		tctx->ltid = -1;
	}
}

/* ---- preemption timer: sub-tick step points ---- */

static int preempt_timer_cb(void *map, int *key, struct bpf_timer *timer)
{
	/* One target CPU per firing, chosen at random: its runner takes the step. */
	s32 slot = cfg.nr_cpus > 1 ? xorshift64(&stats.ctl.rng_timer) % cfg.nr_cpus : 0;
	s64 cur = slot_cur(slot);
	u64 next;

	if (cur >= 0)
		take_step(cur, PCT_STEP_TIMER, slot_cpu(slot));

	/* Uniform in [mean/2, 3*mean/2]. */
	next = cfg.preempt_ns / 2 + xorshift64(&stats.ctl.rng_timer) % (cfg.preempt_ns + 1);
	bpf_timer_start(timer, next, 0);
	return 0;
}

s32 BPF_STRUCT_OPS_SLEEPABLE(pct_init)
{
	struct timer_elem *te;
	u32 key = 0;
	s32 ret;

	ret = scx_bpf_create_dsq(PCT_DSQ, -1);
	if (ret)
		return ret;
	if (!cfg.preempt_ns)
		return 0;

	te = bpf_map_lookup_elem(&preempt_timer, &key);
	if (!te)
		return -2; /* -ENOENT */
	bpf_timer_init(&te->timer, &preempt_timer, CLOCK_MONOTONIC);
	bpf_timer_set_callback(&te->timer, preempt_timer_cb);
	return bpf_timer_start(&te->timer, cfg.preempt_ns, 0);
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

/* ---- syscall tracing: futex events and syscall step points ---- */

/*
 * Raw syscall tracepoints fire for every syscall on the machine, so filter on
 * the scheduling policy first (a plain field read) and only then look up task
 * storage. Only *contended* lock operations reach futex(): an uncontended
 * pthread mutex is a pure userspace atomic and is invisible here.
 */
static __always_inline struct task_ctx *current_target(void)
{
	struct task_struct *cur = bpf_get_current_task_btf();
	struct task_ctx *tctx;

	if (cur->policy != SCHED_EXT_POLICY)
		return NULL;
	tctx = bpf_task_storage_get(&task_ctxs, cur, 0, 0);
	if (!tctx || tctx->ltid < 0)
		return NULL;
	return tctx;
}

SEC("tp_btf/sys_enter")
int BPF_PROG(on_sys_enter, struct pt_regs *regs, long id)
{
	struct task_ctx *tctx = current_target();
	s32 tid;

	if (!tctx)
		return 0;
	tid = bpf_get_current_pid_tgid() & 0xffffffff;
	if (id == SYS_FUTEX_NR)
		emit(PCT_EV_FUTEX_ENTER, tctx->ltid, tid,
		     BPF_CORE_READ(regs, di), BPF_CORE_READ(regs, si));
	take_step(tctx->ltid, PCT_STEP_SYSCALL, bpf_get_smp_processor_id());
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

/* ---- crash capture ---- */

struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, 1);
	__type(key, u32);
	__type(value, struct pct_crash);
} crash SEC(".maps");

static __always_inline bool sig_is_crash(int sig)
{
	/* Signals whose default action is a core dump: program faults and abort(). */
	return sig == 4 /* SIGILL */ || sig == 5 /* SIGTRAP */ || sig == 6 /* SIGABRT */ ||
	       sig == 7 /* SIGBUS */ || sig == 8 /* SIGFPE */ || sig == 11 /* SIGSEGV */ ||
	       sig == 31 /* SIGSYS */;
}

/*
 * signal_deliver runs in the receiving thread just before the signal is acted
 * on, so for a synchronous fault the user registers are those of the faulting
 * instruction and the user stack is the crash stack. Only signals left at
 * their default action (the ones that kill the process) are recorded, and
 * only the first per run.
 */
SEC("tp_btf/signal_deliver")
int BPF_PROG(on_signal_deliver, int sig, struct kernel_siginfo *info, struct k_sigaction *ka)
{
	struct task_ctx *tctx;
	struct pct_crash *c;
	u32 key = 0;
	long n;

	if (!sig_is_crash(sig) || BPF_CORE_READ(ka, sa.sa_handler) != (void *)0 /* SIG_DFL */)
		return 0;
	tctx = current_target();
	if (!tctx)
		return 0;
	c = bpf_map_lookup_elem(&crash, &key);
	if (!c || !__sync_bool_compare_and_swap(&c->valid, 0, 1))
		return 0;
	c->tid = bpf_get_current_pid_tgid() & 0xffffffff;
	c->ltid = tctx->ltid;
	c->sig = sig;
	c->sig_code = BPF_CORE_READ(info, si_code);
	c->fault_addr = (u64)BPF_CORE_READ(info, _sifields._sigfault._addr);
	c->ts_ns = bpf_ktime_get_ns();
	n = bpf_get_stack(ctx, c->frames, sizeof(c->frames),
			  BPF_F_USER_STACK | BPF_F_USER_BUILD_ID);
	c->nr_frames = n > 0 ? n / sizeof(struct pct_frame) : 0;
	return 0;
}

/* ---- instruction-count steps (option C) ---- */

/*
 * Attached by userspace (--instr-period P) to one hardware counter on the
 * target CPU that counts user-mode instructions only and overflows every P.
 * Runs in NMI context: no task storage, no locks. The running target thread
 * of this CPU is its stats.cur_ltid1 slot; overflows while anything else runs there
 * (another process's user code) are ignored. A change point here calls
 * scx_bpf_kick_cpu(), which only sets a bit and queues irq_work, so the
 * preemption lands a few microseconds later at that point in user code.
 */
SEC("perf_event")
int on_instr_overflow(struct bpf_perf_event_data *ctx)
{
	struct pct_thread_info *info;
	s32 cpu = bpf_get_smp_processor_id();
	s64 cur = slot_cur(cpu_slot(cpu));

	if (cur < 0) {
		__sync_fetch_and_add(&stats.nr_instr_ignored, 1);
		return 0;
	}
	info = info_of(cur);
	if (!info || info->tid != (s32)(bpf_get_current_pid_tgid() & 0xffffffff)) {
		__sync_fetch_and_add(&stats.nr_instr_ignored, 1);
		return 0;
	}
	take_step(cur, PCT_STEP_INSTR, cpu);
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
	.tick		= (void *)pct_tick,
	.init_task	= (void *)pct_init_task,
	.enable		= (void *)pct_enable,
	.disable	= (void *)pct_disable,
	.init		= (void *)pct_init,
	.exit		= (void *)pct_exit,
	.flags		= SCX_OPS_SWITCH_PARTIAL,
	.timeout_ms	= 5000,
	.name		= "pctsched",
};
