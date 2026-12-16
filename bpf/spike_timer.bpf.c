/* SPDX-License-Identifier: GPL-2.0 */
/* Probe 3: may a perf_event program start a BPF timer (whose callback could
 * then kick the CPU), and does it work at runtime from the PMU interrupt? */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include "spike_shared.h"

char _license[] SEC("license") = "GPL";
struct spike_stats stats;

struct timer_elem {
	struct bpf_timer t;
};

struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, 1);
	__type(key, u32);
	__type(value, struct timer_elem);
} timers SEC(".maps");

static int timer_cb(void *map, int *key, struct bpf_timer *t)
{
	u64 lat = bpf_ktime_get_ns() - stats.armed_at_ns;

	__sync_fetch_and_add(&stats.timer_fired, 1);
	__sync_fetch_and_add(&stats.timer_lat_sum_ns, lat);
	if (lat > stats.timer_lat_max_ns)
		stats.timer_lat_max_ns = lat;
	return 0;
}

SEC("perf_event")
int on_overflow(struct bpf_perf_event_data *ctx)
{
	struct timer_elem *e;
	u32 key = 0;
	long r;

	__sync_fetch_and_add(&stats.overflows, 1);
	e = bpf_map_lookup_elem(&timers, &key);
	if (!e)
		return 0;
	if (!stats.timer_ready) {
		r = bpf_timer_init(&e->t, &timers, 1 /* CLOCK_MONOTONIC */);
		stats.timer_init_ret = r;
		bpf_timer_set_callback(&e->t, timer_cb);
		stats.timer_ready = 1;
	}
	stats.armed_at_ns = bpf_ktime_get_ns();
	r = bpf_timer_start(&e->t, 0, 0);
	if (r) {
		__sync_fetch_and_add(&stats.timer_start_err, 1);
		stats.timer_start_last_err = r;
	} else {
		__sync_fetch_and_add(&stats.timer_start_ok, 1);
	}
	return 0;
}
