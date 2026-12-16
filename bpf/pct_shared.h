/* SPDX-License-Identifier: GPL-2.0 */
/* Layout shared between pct.bpf.c and src/pctsched.cpp. */
#ifndef __PCT_SHARED_H
#define __PCT_SHARED_H

#include "shared_types.h"

/* Logical thread IDs beyond this are still scheduled, just not tracked. */
#define PCT_MAX_THREADS 1024

/* Default flight-recorder size; override with --ringbuf-mb. */
#define PCT_RINGBUF_DEFAULT_MB 16

enum pct_event_type {
	PCT_EV_CREATE = 1,	/* thread entered SCHED_EXT (got its ltid) */
	PCT_EV_EXIT,		/* thread left SCHED_EXT (exited) */
	PCT_EV_WAKEUP,		/* became runnable; arg0 = enq_flags */
	PCT_EV_RUNNING,		/* put on the CPU */
	PCT_EV_STOPPING,	/* taken off the CPU; arg0 = 1 if still runnable (preempted) */
	PCT_EV_BLOCK,		/* stopped being runnable (sleep/wait); arg0 = deq_flags */
	PCT_EV_FUTEX_ENTER,	/* futex() entered; arg0 = uaddr, arg1 = op */
	PCT_EV_FUTEX_EXIT,	/* futex() returned; arg0 = return value */
	PCT_EV__MAX,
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
 * Set by userspace before load (lives in .rodata, so the verifier sees the
 * values as constants).
 */
struct pct_config {
	u32 target_cpu;		/* every target thread runs here and only here */
	u32 _pad;
	u64 slice_ns;		/* time slice given to each dispatched thread */
};

/* One entry per logical thread ID in the thread_info array map. */
struct pct_thread_info {
	s32 tid;		/* kernel TID; differs between runs */
	s32 tgid;
	u64 nr_runs;		/* times it was put on the CPU */
	u64 nr_preempted;	/* times it came off the CPU while still runnable */
	u64 runtime_ns;
};

/* Whole-run counters: the only global in .bss. */
struct pct_stats {
	u64 nr_threads;		/* next logical thread ID to hand out */
	u64 nr_untracked;	/* threads beyond PCT_MAX_THREADS */
	u64 nr_enqueued;
	u64 nr_dispatched;
	u64 nr_runs;		/* ops.running() calls */
	u64 nr_switches;	/* runs where a *different* target thread took over */
	u64 nr_wrong_cpu;	/* runs observed off target_cpu: must stay 0 */
	u64 nr_no_ctx;		/* task storage missing: must stay 0 */
	u64 nr_events;		/* events recorded this run (next seq) */
	u64 nr_dropped;		/* ring buffer full: trace is incomplete */
	s64 last_ltid1;		/* logical thread that ran last, plus 1; 0 = none */
	struct scx_exit_record exit;
};

#endif /* __PCT_SHARED_H */
