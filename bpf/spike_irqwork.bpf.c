/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Probe 4: the fallback path. The PMU overflow handler runs in NMI context,
 * where sched_ext kfuncs are probably not allowed. Instead it marks the CPU
 * pending and submits a ring-buffer record with BPF_RB_FORCE_WAKEUP, which
 * queues irq_work on this CPU: a self-interrupt that fires as soon as the NMI
 * returns. A tp_btf program on irq_work_entry (a TRACING program, which *may*
 * call scx_bpf_kick_cpu) consumes the pending mark. This probe measures
 * whether that second interrupt arrives, how fast, and whether the overflowed
 * thread is still the current task when it does.
 */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include "spike_shared.h"

char _license[] SEC("license") = "GPL";
struct spike_stats stats;

struct pending {
	u64 stamp_ns;	/* 0 = nothing pending */
	s32 tid;
	s32 _pad;
};

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, u32);
	__type(value, struct pending);
} pend SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 64 * 1024);
} doorbell SEC(".maps");

SEC("perf_event")
int on_overflow(struct bpf_perf_event_data *ctx)
{
	struct pending *p;
	u32 key = 0;
	u64 *rec;

	__sync_fetch_and_add(&stats.overflows, 1);
	p = bpf_map_lookup_elem(&pend, &key);
	if (!p)
		return 0;
	if (p->stamp_ns)
		__sync_fetch_and_add(&stats.pending_overwritten, 1);
	p->stamp_ns = bpf_ktime_get_ns();
	p->tid = bpf_get_current_pid_tgid() & 0xffffffff;

	rec = bpf_ringbuf_reserve(&doorbell, sizeof(*rec), 0);
	if (!rec) {
		__sync_fetch_and_add(&stats.rb_reserve_failed, 1);
		return 0;
	}
	*rec = p->stamp_ns;
	bpf_ringbuf_submit(rec, BPF_RB_FORCE_WAKEUP);
	__sync_fetch_and_add(&stats.rb_submitted, 1);
	return 0;
}

SEC("tp_btf/irq_work_entry")
int BPF_PROG(on_irq_work_entry, int vector)
{
	struct pending *p;
	u32 key = 0;
	u64 lat;

	p = bpf_map_lookup_elem(&pend, &key);
	if (!p)
		return 0;
	__sync_fetch_and_add(&stats.irqwork_entries, 1);
	if (!p->stamp_ns)
		return 0;
	lat = bpf_ktime_get_ns() - p->stamp_ns;
	__sync_fetch_and_add(&stats.irqwork_matched, 1);
	__sync_fetch_and_add(&stats.irqwork_lat_sum_ns, lat);
	if (lat > stats.irqwork_lat_max_ns)
		stats.irqwork_lat_max_ns = lat;
	if ((s32)(bpf_get_current_pid_tgid() & 0xffffffff) == p->tid)
		__sync_fetch_and_add(&stats.irqwork_same_task, 1);
	p->stamp_ns = 0;
	return 0;
}
