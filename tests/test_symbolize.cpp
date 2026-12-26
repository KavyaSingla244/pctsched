// Symbolizer fallbacks: a frame in a system library nobody indexed (found
// through the ldconfig cache), and a program started by a wrapper script.
#include "symbolize.hpp"

#include <elf.h>
#include <link.h>
#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

using namespace pct;

static int failures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            failures++;                                                  \
        }                                                                \
    } while (0)

struct Want {
    const char *name_part;  // "" = the main program
    unsigned char id[20];
    bool found;
};

static int find_build_id(struct dl_phdr_info *info, size_t, void *arg) {
    auto *w = static_cast<Want *>(arg);
    bool match = *w->name_part ? strstr(info->dlpi_name, w->name_part) != nullptr
                               : info->dlpi_name[0] == '\0';
    if (!match || w->found) return 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) &p = info->dlpi_phdr[i];
        if (p.p_type != PT_NOTE) continue;
        const char *pos = reinterpret_cast<const char *>(info->dlpi_addr + p.p_vaddr);
        const char *end = pos + p.p_memsz;
        while (pos + sizeof(ElfW(Nhdr)) <= end) {
            const auto *n = reinterpret_cast<const ElfW(Nhdr) *>(pos);
            const char *name = pos + sizeof(*n);
            const char *desc = name + ((n->n_namesz + 3) & ~3u);
            if (n->n_type == NT_GNU_BUILD_ID && n->n_descsz == 20 && memcmp(name, "GNU", 4) == 0) {
                memcpy(w->id, desc, 20);
                w->found = true;
                return 1;
            }
            pos = desc + ((n->n_descsz + 3) & ~3u);
        }
    }
    return 0;
}

static bool file_offset_of(const void *addr, std::string &path, uint64_t &off) {
    ProcessMaps maps;
    return maps.load(getpid()) && maps.locate(reinterpret_cast<uint64_t>(addr), path, off);
}

__attribute__((noinline)) void marker_function() { asm volatile(""); }

int main(int, char **argv) {
    // 1. libc frame, symbolizer never told about libc.
    {
        Want w{"libc.so", {}, false};
        dl_iterate_phdr(find_build_id, &w);
        CHECK(w.found);
        std::string path;
        uint64_t off = 0;
        CHECK(file_offset_of(reinterpret_cast<const void *>(&pthread_mutex_lock), path, off));
        Symbolizer s;
        Frame f = s.from_build_id(w.id, off, false);
        printf("libc frame: %s\n", f.str().c_str());
        CHECK(f.known);
        CHECK(f.function.find("mutex_lock") != std::string::npos);
    }
    // 2. Target is a wrapper script that execs this binary.
    {
        char exe[4096];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        CHECK(n > 0);
        exe[n > 0 ? n : 0] = '\0';
        std::string script = std::string("/tmp/pct_wrap_") + std::to_string(getpid()) + ".sh";
        {
            std::ofstream o(script);
            o << "#!/bin/sh\ncd /tmp && exec \"" << exe << "\" --flag \"$@\"\n";
        }
        Want w{"", {}, false};
        dl_iterate_phdr(find_build_id, &w);
        CHECK(w.found);
        std::string path;
        uint64_t off = 0;
        CHECK(file_offset_of(reinterpret_cast<const void *>(&marker_function), path, off));
        Symbolizer s;
        s.add_program(script);
        Frame f = s.from_build_id(w.id, off, false);
        printf("script target frame: %s\n", f.str().c_str());
        CHECK(f.function == "marker_function()");
        unlink(script.c_str());
    }
    (void)argv;
    if (failures) fprintf(stderr, "%d check(s) failed\n", failures);
    return failures ? 1 : 0;
}
