/* SPDX-License-Identifier: GPL-2.0 */
/* PMU spike: counters shared by the probe objects and src/spike/pmu_spike.cpp. */
#ifndef __SPIKE_SHARED_H
#define __SPIKE_SHARED_H

#include "shared_types.h"

#define SPIKE_NR_IPS 256

struct spike_stats {
	u64 overflows;		/* perf_event program invocations */
	u64 user_mode;		/* interrupted in user mode (cs & 3) */
	u64 kernel_mode;
	u64 nr_ips;		/* entries written to ips[] (wraps) */
	u64 ips[SPIKE_NR_IPS];	/* sampled user instruction pointers */
	/* timer probe */
	s64 timer_init_ret;
	u64 timer_start_ok;
	u64 timer_start_err;
	s64 timer_start_last_err;
	u64 timer_fired;
	u64 timer_lat_sum_ns;	/* overflow -> timer callback */
	u64 timer_lat_max_ns;
	/* irq_work probe */
	u64 rb_submitted;
	u64 rb_reserve_failed;
	u64 irqwork_entries;	/* irq_work_entry on any CPU while armed */
	u64 irqwork_matched;	/* ... that consumed a pending overflow */
	u64 irqwork_same_task;	/* ... while the overflowed thread was current */
	u64 irqwork_lat_sum_ns;	/* overflow -> irq_work_entry */
	u64 irqwork_lat_max_ns;
	u64 pending_overwritten;/* a second overflow before the first was consumed */
	/* kick probe */
	u64 kick_called;
	/* timer probe state (kept here so `stats` is the only .bss global) */
	u64 armed_at_ns;
	u64 timer_ready;
};

#endif /* __SPIKE_SHARED_H */
