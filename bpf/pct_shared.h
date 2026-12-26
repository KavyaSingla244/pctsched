/* SPDX-License-Identifier: GPL-2.0 */
/* Layout shared between pct.bpf.c and the userspace tools. */
#ifndef __PCT_SHARED_H
#define __PCT_SHARED_H

#include "shared_types.h"

/* Logical thread IDs beyond this are still scheduled, just not tracked. */
#define PCT_MAX_THREADS 1024

/* Default flight-recorder size; override with --ringbuf-mb. */
#define PCT_RINGBUF_DEFAULT_MB 16

/* PCT bug depth d: d-1 priority change points per run. */
#define PCT_MAX_DEPTH 8
#define PCT_MAX_CHANGE_POINTS (PCT_MAX_DEPTH - 1)

/*
 * Priorities: higher runs first. Initial priorities are random in
 * [PCT_PRIO_INITIAL_MIN, 2^31); the i-th change point (0-based, in step order)
 * drops the running thread to depth-1-i, below every initial priority; the
 * starvation guard drops a hog to PCT_PRIO_STARVED, below everything.
 */
#define PCT_PRIO_STARVED 0
#define PCT_PRIO_INITIAL_MIN 1024

enum pct_event_type {
	PCT_EV_CREATE = 1,	/* thread entered SCHED_EXT (got its ltid); arg0 = tgid */
	PCT_EV_EXIT,		/* thread left SCHED_EXT (exited) */
	PCT_EV_WAKEUP,		/* became runnable; arg0 = enq_flags */
	PCT_EV_RUNNING,		/* put on the CPU */
	PCT_EV_STOPPING,	/* taken off the CPU; arg0 = 1 if still runnable (preempted) */
	PCT_EV_BLOCK,		/* stopped being runnable (sleep/wait); arg0 = deq_flags */
	PCT_EV_FUTEX_ENTER,	/* futex() entered; arg0 = uaddr, arg1 = op */
	PCT_EV_FUTEX_EXIT,	/* futex() returned; arg0 = return value */
	PCT_EV_PRIO,		/* priority set; arg0 = new prio, arg1 = PCT_PRIO_ARG(reason, step) */
	PCT_EV__MAX,
};

enum pct_prio_reason {
	PCT_PRIO_R_INITIAL = 0,		/* random priority at thread start */
	PCT_PRIO_R_CHANGE_POINT,	/* PCT change point hit at `step` */
	PCT_PRIO_R_STARVED,		/* starvation guard demoted a CPU hog */
};

#define PCT_PRIO_ARG(reason, step) (((u64)(reason) << 56) | ((step) & ((1ULL << 56) - 1)))
#define PCT_PRIO_ARG_REASON(arg) ((u32)((arg) >> 56))
#define PCT_PRIO_ARG_STEP(arg) ((arg) & ((1ULL << 56) - 1))

/* Where a step (a point a change point can land on) came from. */
enum pct_step_source {
	PCT_STEP_SYSCALL = 0,	/* a target thread entered a syscall */
	PCT_STEP_TIMER,		/* preemption timer fired while a target thread ran */
	PCT_STEP_CREATE,	/* the running thread just created another thread */
	PCT_STEP_INSTR,		/* the running thread retired another instr_period user instructions */
};

/*
 * One flight-recorder record. `seq` is a per-run total order assigned in BPF;
 * `ltid` is the logical thread ID, stable across runs; `tid` is informational.
 */
struct pct_event {
	u64 seq;
	u64 ts_ns;		/* bpf_ktime_get_ns() */
	u64 arg0;
	u64 arg1;
	s32 ltid;		/* -1 if the task had no ltid yet */
	s32 tid;
	u16 type;		/* enum pct_event_type */
	u16 cpu;
	u32 _pad;
};

/*
 * Session-wide settings, set by userspace before load (lives in .rodata, so
 * the verifier sees the values as constants).
 */
#define PCT_MAX_CPUS 8

struct pct_config {
	u32 target_cpu;		/* cpus[0]; the only target CPU when nr_cpus == 1 */
	u32 depth;		/* 0 = FIFO (Phase 1 behaviour), >= 1 = PCT */
	u64 slice_ns;		/* time slice given to each dispatched thread */
	u64 preempt_ns;		/* mean preemption-timer interval; 0 = no timer */
	u64 starve_ns;		/* demote a thread running this long while others wait */
	u32 nr_cpus;		/* target threads run on cpus[0..nr_cpus-1] (Phase 6) */
	u32 _pad;
	u32 cpus[PCT_MAX_CPUS];
};

/* One entry per logical thread ID in the thread_info array map. */
struct pct_thread_info {
	s32 tid;		/* kernel TID; differs between runs */
	s32 tgid;
	u64 prio;		/* current PCT priority (higher runs first) */
	u64 nr_runs;		/* times it was put on the CPU */
	u64 nr_preempted;	/* times it came off the CPU while still runnable */
	u64 runtime_ns;
};

/* Per-run inputs, written by userspace together with the zeroed counters. */
struct pct_run_ctl {
	u64 rng_prio;		/* xorshift state for initial priorities */
	u64 rng_timer;		/* xorshift state for timer jitter */
	u32 nr_change_points;
	u32 _pad;
	u64 change_points[PCT_MAX_CHANGE_POINTS];	/* sorted step numbers, 1-based */
};

/* The only global in .bss: per-run inputs plus counters. */
/*
 * First fatal signal delivered to a target thread in a run: who, which
 * signal, and its user stack as (build-id, file offset) pairs so userspace
 * can symbolize it after the process is gone. Filled once per run.
 */
#define PCT_CRASH_FRAMES 32
#define PCT_BUILD_ID_SIZE 20

struct pct_frame {		/* layout of the kernel's struct bpf_stack_build_id */
	s32 status;		/* 0 empty, 1 build-id + offset valid, 2 raw ip only */
	unsigned char build_id[PCT_BUILD_ID_SIZE];
	u64 offset_or_ip;
};

struct pct_crash {
	u64 valid;		/* set once, by compare-and-swap */
	s32 tid;
	s32 ltid;
	s32 sig;
	s32 sig_code;
	u32 nr_frames;
	u32 _pad;
	u64 fault_addr;
	u64 ts_ns;
	struct pct_frame frames[PCT_CRASH_FRAMES];
};

struct pct_stats {
	struct pct_run_ctl ctl;
	u64 nr_threads;		/* next logical thread ID to hand out */
	u64 nr_untracked;	/* threads beyond PCT_MAX_THREADS */
	u64 nr_enqueued;
	u64 nr_dispatched;
	u64 nr_runs;		/* ops.running() calls */
	u64 nr_switches;	/* runs where a *different* target thread took over */
	u64 nr_wrong_cpu;	/* runs observed off the target CPUs: must stay 0 */
	u64 nr_no_ctx;		/* task storage missing: must stay 0 */
	u64 nr_events;		/* events recorded this run (next seq) */
	u64 nr_dropped;		/* ring buffer full: trace is incomplete */
	u64 nr_steps;		/* PCT steps taken (syscall + timer, 2+ live threads) */
	u64 nr_syscall_steps;
	u64 nr_timer_steps;
	u64 nr_create_steps;
	u64 nr_instr_steps;
	u64 nr_instr_ignored;	/* counter overflow while no target thread ran */
	u64 nr_change_points_hit;
	u64 nr_starved;		/* starvation-guard demotions */
	u64 nr_wakeup_preempts;	/* higher-priority wakeup preempted the runner */
	u64 nr_kept_prev;	/* slice ended but the runner still outranked the queue */
	u64 nr_serial_points;	/* step points skipped: fewer than 2 live threads */
	u64 nr_live;		/* target threads currently alive */
	u64 fifo_seq;		/* enqueue counter for FIFO mode */
	/* Per target CPU (index = slot in cfg.cpus): the target thread running
	 * there now, and the one that ran there last, plus 1; 0 = none. */
	s64 cur_ltid1[PCT_MAX_CPUS];
	s64 last_ltid1[PCT_MAX_CPUS];
	u64 nr_parallel;	/* ops.running() while another target CPU also ran a target thread */
	u64 nr_aged;		/* runner demoted because a queued thread waited starve_ns */
	struct scx_exit_record exit;
};

#endif /* __PCT_SHARED_H */
