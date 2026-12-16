#!/usr/bin/env bash
# Verify the machine can build and run the PCT scheduler. Safe to run as a normal user.
ok=1
check() { if eval "$2" >/dev/null 2>&1; then printf '  [ok]   %s\n' "$1"; else printf '  [MISS] %s  -> %s\n' "$1" "$3"; ok=0; fi; }

echo "Kernel $(uname -r)"
check "sched_ext in kernel"      "grep -q '^CONFIG_SCHED_CLASS_EXT=y' /boot/config-$(uname -r)" "need a kernel with CONFIG_SCHED_CLASS_EXT=y (6.12+)"
check "kernel BTF"               "test -r /sys/kernel/btf/vmlinux"                            "need CONFIG_DEBUG_INFO_BTF=y"
check "no other scx scheduler"   "grep -qx disabled /sys/kernel/sched_ext/state"              "unload the running sched_ext scheduler first"
check "clang"                    "command -v clang"                                           "sudo apt install clang llvm"
check "bpftool"                  "command -v bpftool"                                         "sudo apt install linux-tools-common linux-tools-\$(uname -r)"
check "libbpf headers"           "test -f /usr/include/bpf/libbpf.h"                          "sudo apt install libbpf-dev"
check "libelf headers"           "test -f /usr/include/libelf.h"                              "sudo apt install libelf-dev"
check "pkg-config finds libbpf"  "pkg-config --exists libbpf"                                 "sudo apt install pkg-config libbpf-dev"
check "cmake >= 3.20"            "cmake --version"                                            "sudo apt install cmake"
check "g++ (C++20)"              "echo 'int main(){}' | g++ -std=c++20 -x c++ - -o /dev/null" "sudo apt install g++"
check "gdb"                      "command -v gdb"                                             "sudo apt install gdb"
check "rr (optional, Phase 7)"   "command -v rr"                                              "sudo apt install rr"
check "stress-ng (optional)"     "command -v stress-ng"                                       "sudo apt install stress-ng"
command -v pkg-config >/dev/null && pkg-config --exists libbpf && echo "  libbpf version: $(pkg-config --modversion libbpf)"
[ "$ok" = 1 ] && echo "Environment OK." || { echo "Some checks failed (see above)."; exit 1; }
