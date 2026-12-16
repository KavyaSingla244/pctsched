/* SPDX-License-Identifier: GPL-2.0 */
/* Layout shared between pct.bpf.c and src/pctsched.cpp. */
#ifndef __PCT_SHARED_H
#define __PCT_SHARED_H

#include "shared_types.h"

/* Logical thread IDs beyond this are still scheduled, just not tracked. */
#define PCT_MAX_THREADS 1024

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
	s64 last_ltid1;		/* logical thread that ran last, plus 1; 0 = none */
	struct scx_exit_record exit;
};

#endif /* __PCT_SHARED_H */
