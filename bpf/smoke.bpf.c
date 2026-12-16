/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Phase 0 smoke-test scheduler.
 *
 * A global-FIFO scheduler (same idea as upstream scx_simple) running in
 * partial-switch mode: only tasks whose policy is SCHED_EXT are scheduled
 * here; everything else stays on EEVDF. Its only job is to prove the toolchain,
 * the kernel and the loader work end to end before Phase 1 adds pinning.
 */
#include "scx_common.h"
#include "smoke_shared.h"

char _license[] SEC("license") = "GPL";

#define SHARED_DSQ 0

/*
 * The only global: userspace reads it through the mmap'ed .bss map, so the
 * layout is fixed by smoke_shared.h rather than by compiler ordering.
 */
struct smoke_stats stats;

s32 BPF_STRUCT_OPS(smoke_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	bool is_idle = false;
	s32 cpu;

	cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
	if (is_idle) {
		__sync_fetch_and_add(&stats.nr_local_direct, 1);
		scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, SCX_SLICE_DFL, 0);
	}
	return cpu;
}

void BPF_STRUCT_OPS(smoke_enqueue, struct task_struct *p, u64 enq_flags)
{
	__sync_fetch_and_add(&stats.nr_enqueued, 1);
	scx_bpf_dsq_insert(p, SHARED_DSQ, SCX_SLICE_DFL, enq_flags);
}

void BPF_STRUCT_OPS(smoke_dispatch, s32 cpu, struct task_struct *prev)
{
	if (scx_bpf_dsq_move_to_local(SHARED_DSQ))
		__sync_fetch_and_add(&stats.nr_dispatched, 1);
}

void BPF_STRUCT_OPS(smoke_enable, struct task_struct *p)
{
	__sync_fetch_and_add(&stats.nr_enabled, 1);
}

s32 BPF_STRUCT_OPS_SLEEPABLE(smoke_init)
{
	return scx_bpf_create_dsq(SHARED_DSQ, -1);
}

void BPF_STRUCT_OPS(smoke_exit, struct scx_exit_info *ei)
{
	stats.exit.kind = BPF_CORE_READ(ei, kind);
	stats.exit.exit_code = BPF_CORE_READ(ei, exit_code);
	bpf_probe_read_kernel_str(stats.exit.reason, sizeof(stats.exit.reason),
				  BPF_CORE_READ(ei, reason));
	bpf_probe_read_kernel_str(stats.exit.msg, sizeof(stats.exit.msg),
				  BPF_CORE_READ(ei, msg));
}

SEC(".struct_ops.link")
struct sched_ext_ops smoke_ops = {
	.select_cpu	= (void *)smoke_select_cpu,
	.enqueue	= (void *)smoke_enqueue,
	.dispatch	= (void *)smoke_dispatch,
	.enable		= (void *)smoke_enable,
	.init		= (void *)smoke_init,
	.exit		= (void *)smoke_exit,
	.flags		= SCX_OPS_SWITCH_PARTIAL,
	.timeout_ms	= 5000,
	.name		= "pct_smoke",
};
