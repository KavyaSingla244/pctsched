/* SPDX-License-Identifier: GPL-2.0 */
/* Probe 1: does an instruction-count overflow program run, and where does it
 * interrupt the target (user vs kernel mode, which instruction)? */
#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include "spike_shared.h"

char _license[] SEC("license") = "GPL";
struct spike_stats stats;

SEC("perf_event")
int on_overflow(struct bpf_perf_event_data *ctx)
{
	u64 i;

	/* perf_event contexts allow only full 8-byte reads: cs is a 2-byte
	 * field inside an 8-byte slot, so read the whole slot. */
	u64 cs = *(u64 *)((char *)ctx + __builtin_offsetof(struct bpf_perf_event_data, regs) +
			  __builtin_offsetof(struct pt_regs, cs));

	__sync_fetch_and_add(&stats.overflows, 1);
	if (cs & 3) {
		__sync_fetch_and_add(&stats.user_mode, 1);
		i = __sync_fetch_and_add(&stats.nr_ips, 1);
		stats.ips[i & (SPIKE_NR_IPS - 1)] = ctx->regs.ip;
	} else {
		__sync_fetch_and_add(&stats.kernel_mode, 1);
	}
	return 0;	/* no perf sample output needed */
}
