/* SPDX-License-Identifier: GPL-2.0 */
/* Layout shared between smoke.bpf.c and the userspace loader. */
#ifndef __SMOKE_SHARED_H
#define __SMOKE_SHARED_H

#ifndef __VMLINUX_H__
#include <linux/types.h>
typedef __u64 u64;
typedef __s64 s64;
typedef __s32 s32;
#endif

#define PCT_EXIT_REASON_LEN 128
#define PCT_EXIT_MSG_LEN 1024

/*
 * Copied out of ops.exit() so userspace can tell *why* the scheduler was
 * unloaded: normal unregister, watchdog stall, or BPF runtime error.
 */
struct scx_exit_record {
	s32 kind;		/* enum scx_exit_kind; 0 = still running */
	s32 _pad;
	s64 exit_code;
	char reason[PCT_EXIT_REASON_LEN];
	char msg[PCT_EXIT_MSG_LEN];
};

struct smoke_stats {
	u64 nr_enqueued;
	u64 nr_local_direct;	/* inserted straight into an idle CPU's local DSQ */
	u64 nr_dispatched;
	u64 nr_enabled;		/* tasks that entered SCHED_EXT */
	struct scx_exit_record exit;
};

#endif /* __SMOKE_SHARED_H */
