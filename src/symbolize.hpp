// Map code addresses back to functions and source lines.
//
// Two inputs are supported:
//  - (build-id, file offset) pairs, as bpf_get_stack(BPF_F_USER_BUILD_ID)
//    records them: usable after the process is gone, because the build-id
//    names the ELF file and the offset is position-independent;
//  - absolute addresses in a live process, resolved through /proc/pid/maps.
//
// Function names come from the ELF symbol tables (.symtab, else .dynsym);
// source lines from addr2line, only for files that have DWARF line info.
#pragma once

#include <sys/types.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace pct {

struct Frame {
    std::string file;      // basename of the ELF file ("?" if unknown)
    std::string function;  // "?" if no symbol covers the address
    uint64_t func_offset = 0;
    std::string source;    // "file.c:42", or empty
    uint64_t vaddr = 0;    // address relative to the ELF file's link address
    bool known = false;

    std::string str() const;  // "worker+0x1c (lost_update.c:14) [lost_update]"
};

class ElfFile;

class Symbolizer {
public:
    Symbolizer();
    ~Symbolizer();

    // Index an ELF file by its build-id. Returns false if it can't be read.
    bool add_file(const std::string &path);
    // Index an executable and every shared library it loads (via ldd). For a
    // script, also every ELF binary the script names by path.
    void add_program(const std::string &exe);

    // `return_address`: the address is a return address (every frame but the
    // innermost), so look up the call instruction before it.
    Frame from_build_id(const unsigned char build_id[20], uint64_t file_offset,
                        bool return_address);
    Frame from_file_offset(const std::string &path, uint64_t file_offset, bool return_address);
    // Name of the global variable at a data address in a live process
    // ("B", "counter+0x8"), or "" if none (heap, stack, anonymous memory).
    std::string data_symbol(const class ProcessMaps &maps, uint64_t addr);

private:
    Frame resolve(ElfFile &f, uint64_t file_offset, bool return_address);
    ElfFile *by_path(const std::string &path);
    ElfFile *find_system(const std::string &hex_build_id);

    bool system_scanned_ = false;
    std::map<std::string, std::string> system_ids_;  // build-id -> library path

    std::map<std::string, std::unique_ptr<ElfFile>> by_build_id_;  // hex build-id
    std::map<std::string, ElfFile *> by_path_;
    std::map<std::pair<std::string, uint64_t>, std::string> line_cache_;
};

// A live process's executable mappings, for resolving absolute addresses.
class ProcessMaps {
public:
    struct Map {
        uint64_t start, end, offset;
        bool exec;
        std::string path;
    };
    bool load(pid_t pid);
    // file + file offset for a code address, or false if it is not in an
    // executable file mapping.
    bool locate(uint64_t addr, std::string &path, uint64_t &file_offset) const;
    const std::vector<Map> &maps() const { return maps_; }

private:
    std::vector<Map> maps_;
};

std::string hex_build_id(const unsigned char build_id[20]);

}  // namespace pct
