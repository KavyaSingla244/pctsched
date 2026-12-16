/* SPDX-License-Identifier: GPL-2.0 */
/* Probe 2: may a perf_event program call scx_bpf_kick_cpu() directly?
 * This is a load-time (verifier) question. */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include "spike_shared.h"

char _license[] SEC("license") = "GPL";
struct spike_stats stats;

void scx_bpf_kick_cpu(s32 cpu, u64 flags) __ksym;

SEC("perf_event")
int on_overflow(struct bpf_perf_event_data *ctx)
{
	__sync_fetch_and_add(&stats.overflows, 1);
	scx_bpf_kick_cpu(bpf_get_smp_processor_id(), SCX_KICK_PREEMPT);
	__sync_fetch_and_add(&stats.kick_called, 1);
	return 0;
}
