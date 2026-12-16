/* SPDX-License-Identifier: GPL-2.0 */
/* Types shared by every BPF object and its userspace loader. */
#ifndef __SHARED_TYPES_H
#define __SHARED_TYPES_H

#ifndef __VMLINUX_H__
/* Userspace: standard fixed-width types, so printf's PRIu64 etc. match. */
#include <stdint.h>
typedef uint64_t u64;
typedef uint32_t u32;
typedef uint16_t u16;
typedef int64_t s64;
typedef int32_t s32;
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

#endif /* __SHARED_TYPES_H */
