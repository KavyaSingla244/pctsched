/* SPDX-License-Identifier: GPL-2.0 */
/* Layout shared between smoke.bpf.c and the userspace loader. */
#ifndef __SMOKE_SHARED_H
#define __SMOKE_SHARED_H

#include "shared_types.h"

struct smoke_stats {
	u64 nr_enqueued;
	u64 nr_local_direct;	/* inserted straight into an idle CPU's local DSQ */
	u64 nr_dispatched;
	u64 nr_enabled;		/* tasks that entered SCHED_EXT */
	struct scx_exit_record exit;
};

#endif /* __SMOKE_SHARED_H */
