#include "symbolize.hpp"

#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cxxabi.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace pct {

namespace {

std::string basename_of(const std::string &p) {
    size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string shell_quote(const std::string &s) {
    std::string out = "'";
    for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + "'";
}

}  // namespace

std::string hex_build_id(const unsigned char build_id[20]) {
    char b[41];
    for (int i = 0; i < 20; i++) snprintf(b + 2 * i, 3, "%02x", build_id[i]);
    return std::string(b, 40);
}

std::string Frame::str() const {
    char b[64];
    std::string s;
    if (function != "?") {
        snprintf(b, sizeof(b), "+0x%" PRIx64, func_offset);
        s = function + b;
    } else {
        snprintf(b, sizeof(b), "0x%" PRIx64, vaddr);
        s = b;
    }
    if (!source.empty()) s += " (" + source + ")";
    return s + " [" + file + "]";
}

// ---- one ELF file, memory-mapped read-only ----

class ElfFile {
public:
    ~ElfFile() {
        if (base_) munmap(const_cast<char *>(base_), size_);
    }

    // `symbols`: also index the symbol tables (false: build-id only, cheap).
    bool open(const std::string &path, bool symbols = true) {
        path_ = path;
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        struct stat st{};
        if (fstat(fd, &st) || st.st_size < static_cast<off_t>(sizeof(Elf64_Ehdr))) {
            close(fd);
            return false;
        }
        size_ = st.st_size;
        void *m = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);
        if (m == MAP_FAILED) return false;
        base_ = static_cast<const char *>(m);
        eh_ = reinterpret_cast<const Elf64_Ehdr *>(base_);
        if (memcmp(eh_->e_ident, ELFMAG, SELFMAG) || eh_->e_ident[EI_CLASS] != ELFCLASS64)
            return false;
        if (!in_bounds(eh_->e_phoff, uint64_t(eh_->e_phnum) * sizeof(Elf64_Phdr)) ||
            !in_bounds(eh_->e_shoff, uint64_t(eh_->e_shnum) * sizeof(Elf64_Shdr)))
            return false;
        read_build_id();
        if (symbols) read_symbols();
        return true;
    }

    const std::string &path() const { return path_; }
    const std::string &build_id() const { return build_id_; }
    bool has_lines() const { return has_debug_line_; }
    bool has_symtab() const { return has_symtab_; }
    // File that addr2line should read for source lines (a debug file, if
    // the symbols came from one).
    const std::string &line_path() const { return line_path_.empty() ? path_ : line_path_; }

    // A stripped library keeps only .dynsym (exported names). Its separate
    // debug file has the full .symtab: use that for names and lines.
    void take_debug_symbols(ElfFile &dbg) {
        if (!dbg.has_symtab_) return;
        syms_ = std::move(dbg.syms_);
        objs_ = std::move(dbg.objs_);
        has_symtab_ = true;
        if (dbg.has_debug_line_) {
            has_debug_line_ = true;
            line_path_ = dbg.path_;
        }
    }

    // File offset -> link-time virtual address, via the PT_LOAD covering it.
    bool offset_to_vaddr(uint64_t off, uint64_t &vaddr) const {
        for (const Elf64_Phdr &p : phdrs()) {
            uint64_t len = p.p_filesz ? p.p_filesz : p.p_memsz;
            if (p.p_type == PT_LOAD && off >= p.p_offset && off < p.p_offset + len) {
                vaddr = off - p.p_offset + p.p_vaddr;
                return true;
            }
        }
        return false;
    }

    // Function containing vaddr.
    bool lookup(uint64_t vaddr, std::string &name, uint64_t &off) const {
        return find(syms_, vaddr, true, name, off);
    }
    // Global variable containing vaddr (sized symbols only).
    bool lookup_object(uint64_t vaddr, std::string &name, uint64_t &off) const {
        return find(objs_, vaddr, false, name, off);
    }

    // Lowest PT_LOAD address (page-aligned) and whether vaddr is inside any
    // PT_LOAD's memory image (which includes .bss).
    uint64_t first_load_vaddr() const {
        uint64_t lo = UINT64_MAX;
        for (const Elf64_Phdr &p : phdrs())
            if (p.p_type == PT_LOAD) lo = std::min<uint64_t>(lo, p.p_vaddr & ~uint64_t{0xfff});
        return lo == UINT64_MAX ? 0 : lo;
    }
    bool vaddr_loaded(uint64_t v) const {
        for (const Elf64_Phdr &p : phdrs())
            if (p.p_type == PT_LOAD && v >= p.p_vaddr && v < p.p_vaddr + p.p_memsz) return true;
        return false;
    }

private:
    struct Sym {
        uint64_t start, size;
        std::string name;
    };

    static bool find(const std::vector<Sym> &v, uint64_t vaddr, bool zero_size_ok,
                     std::string &name, uint64_t &off) {
        auto it = std::upper_bound(v.begin(), v.end(), vaddr,
                                   [](uint64_t a, const Sym &s) { return a < s.start; });
        if (it == v.begin()) return false;
        --it;
        // Zero-size symbols (hand-written asm) cover up to the next symbol.
        uint64_t end = it->size ? it->start + it->size
                       : zero_size_ok ? (it + 1 != v.end() ? (it + 1)->start : UINT64_MAX)
                                      : it->start;
        if (vaddr >= end) return false;
        name = it->name;
        off = vaddr - it->start;
        return true;
    }

    bool in_bounds(uint64_t off, uint64_t len) const { return off <= size_ && len <= size_ - off; }

    std::vector<Elf64_Phdr> phdrs() const {
        const auto *p = reinterpret_cast<const Elf64_Phdr *>(base_ + eh_->e_phoff);
        return std::vector<Elf64_Phdr>(p, p + eh_->e_phnum);
    }
    const Elf64_Shdr *shdr(unsigned i) const {
        return reinterpret_cast<const Elf64_Shdr *>(base_ + eh_->e_shoff) + i;
    }

    void read_build_id() {
        for (const Elf64_Phdr &p : phdrs()) {
            if (p.p_type != PT_NOTE || !in_bounds(p.p_offset, p.p_filesz)) continue;
            uint64_t pos = p.p_offset, end = p.p_offset + p.p_filesz;
            while (pos + sizeof(Elf64_Nhdr) <= end) {
                const auto *n = reinterpret_cast<const Elf64_Nhdr *>(base_ + pos);
                uint64_t name_off = pos + sizeof(Elf64_Nhdr);
                uint64_t desc_off = name_off + ((n->n_namesz + 3) & ~3u);
                uint64_t next = desc_off + ((n->n_descsz + 3) & ~3u);
                if (next > end) break;
                if (n->n_type == NT_GNU_BUILD_ID && n->n_namesz == 4 &&
                    memcmp(base_ + name_off, "GNU", 4) == 0 && n->n_descsz == 20) {
                    build_id_ = hex_build_id(reinterpret_cast<const unsigned char *>(base_ + desc_off));
                    return;
                }
                pos = next;
            }
        }
    }

    void read_symbols() {
        if (eh_->e_shstrndx >= eh_->e_shnum) return;
        const Elf64_Shdr *shstr = shdr(eh_->e_shstrndx);
        bool have_symtab = false;
        for (unsigned i = 0; i < eh_->e_shnum; i++) {
            const Elf64_Shdr *sh = shdr(i);
            if (sh->sh_type == SHT_SYMTAB) have_symtab = has_symtab_ = true;
            if (in_bounds(shstr->sh_offset, shstr->sh_size) && sh->sh_name < shstr->sh_size &&
                strcmp(base_ + shstr->sh_offset + sh->sh_name, ".debug_line") == 0)
                has_debug_line_ = true;
        }
        for (unsigned i = 0; i < eh_->e_shnum; i++) {
            const Elf64_Shdr *sh = shdr(i);
            if (sh->sh_type != (have_symtab ? SHT_SYMTAB : SHT_DYNSYM)) continue;
            if (sh->sh_link >= eh_->e_shnum || !in_bounds(sh->sh_offset, sh->sh_size)) continue;
            const Elf64_Shdr *str = shdr(sh->sh_link);
            if (!in_bounds(str->sh_offset, str->sh_size)) continue;
            const auto *sym = reinterpret_cast<const Elf64_Sym *>(base_ + sh->sh_offset);
            size_t n = sh->sh_size / sizeof(Elf64_Sym);
            for (size_t j = 0; j < n; j++) {
                int type = ELF64_ST_TYPE(sym[j].st_info);
                if (!sym[j].st_value || sym[j].st_name >= str->sh_size) continue;
                Sym s{sym[j].st_value, sym[j].st_size,
                      std::string(base_ + str->sh_offset + sym[j].st_name)};
                // Versioned names in .symtab: "pthread_mutex_lock@@GLIBC_2.2.5".
                if (size_t at = s.name.find('@'); at != std::string::npos && at > 0)
                    s.name.resize(at);
                if (s.name.empty()) continue;
                if (type == STT_FUNC || type == STT_GNU_IFUNC)
                    syms_.push_back(std::move(s));
                else if (type == STT_OBJECT && s.size)
                    objs_.push_back(std::move(s));
            }
        }
        // Sort by address; among aliases at one address prefer a sized,
        // non-underscore name (pthread_mutex_lock over __pthread_mutex_lock).
        std::sort(syms_.begin(), syms_.end(), [](const Sym &a, const Sym &b) {
            if (a.start != b.start) return a.start < b.start;
            bool au = a.name[0] == '_', bu = b.name[0] == '_';
            if (au != bu) return !au;
            return a.size > b.size;
        });
        syms_.erase(std::unique(syms_.begin(), syms_.end(),
                                [](const Sym &a, const Sym &b) { return a.start == b.start; }),
                    syms_.end());
        std::sort(objs_.begin(), objs_.end(),
                  [](const Sym &a, const Sym &b) { return a.start < b.start; });
    }

    std::string path_, build_id_;
    const char *base_ = nullptr;
    size_t size_ = 0;
    const Elf64_Ehdr *eh_ = nullptr;
    std::vector<Sym> syms_, objs_;
    bool has_debug_line_ = false, has_symtab_ = false;
    std::string line_path_;
};

// ---- Symbolizer ----

Symbolizer::Symbolizer() = default;
Symbolizer::~Symbolizer() = default;

bool Symbolizer::add_file(const std::string &path) {
    if (by_path_.count(path)) return true;
    auto f = std::make_unique<ElfFile>();
    if (!f->open(path) || f->build_id().empty()) return false;
    if (!f->has_symtab() && !by_build_id_.count(f->build_id())) {
        const std::string &id = f->build_id();
        ElfFile dbg;
        std::string dp = "/usr/lib/debug/.build-id/" + id.substr(0, 2) + "/" + id.substr(2) + ".debug";
        if (access(dp.c_str(), R_OK) == 0 && dbg.open(dp) && dbg.build_id() == id)
            f->take_debug_symbols(dbg);
    }
    // The same file may arrive under several paths (relative on the command
    // line, absolute in /proc/pid/maps): keep one object per build-id.
    auto [it, inserted] = by_build_id_.try_emplace(f->build_id(), std::move(f));
    by_path_[path] = it->second.get();
    return true;
}

// A target given as a script ("#!/bin/sh ... exec ./server") runs other
// binaries; index every existing ELF file the script names by path.
static std::vector<std::string> elf_paths_in_script(const std::string &script) {
    std::vector<std::string> out;
    std::ifstream in(script);
    char magic[2] = {};
    if (!in.read(magic, 2) || magic[0] != '#' || magic[1] != '!') return out;
    std::string dir = script.rfind('/') == std::string::npos ? "." : script.substr(0, script.rfind('/'));
    std::string tok;
    in.seekg(0);
    while (in >> tok) {
        while (!tok.empty() && strchr("\"';&|()<>`", tok.back())) tok.pop_back();
        while (!tok.empty() && strchr("\"';&|()<>`", tok.front())) tok.erase(0, 1);
        if (tok.empty() || tok.find('$') != std::string::npos) continue;
        if (tok.find('/') == std::string::npos) continue;
        std::string path = tok[0] == '/' ? tok : dir + "/" + tok;
        std::ifstream f(path, std::ios::binary);
        char m[4] = {};
        if (f.read(m, 4) && memcmp(m, ELFMAG, SELFMAG) == 0) out.push_back(path);
    }
    return out;
}

void Symbolizer::add_program(const std::string &exe) {
    for (const std::string &p : elf_paths_in_script(exe)) add_program(p);
    add_file(exe);
    // ldd prints "libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x...)" and
    // "/lib64/ld-linux-x86-64.so.2 (0x...)".
    FILE *p = popen(("ldd " + shell_quote(exe) + " 2>/dev/null").c_str(), "r");
    if (!p) return;
    char line[1024];
    while (fgets(line, sizeof(line), p)) {
        std::string l(line);
        size_t arrow = l.find("=> ");
        size_t start = arrow != std::string::npos ? arrow + 3 : l.find('/');
        if (start == std::string::npos || start >= l.size() || l[start] != '/') continue;
        size_t end = l.find(' ', start);
        add_file(l.substr(start, end == std::string::npos ? std::string::npos : end - start));
    }
    pclose(p);
}

ElfFile *Symbolizer::by_path(const std::string &path) {
    auto it = by_path_.find(path);
    if (it != by_path_.end()) return it->second;
    return add_file(path) ? by_path_[path] : nullptr;
}

// An unknown build-id: a library the target loaded without ldd seeing it
// (dlopen, or a program started by a wrapper). Look for it among the
// system's shared libraries (the ldconfig cache) and separate debug files.
ElfFile *Symbolizer::find_system(const std::string &id) {
    if (!system_scanned_) {
        system_scanned_ = true;
        // "\tlibc.so.6 (libc6,x86-64) => /lib/x86_64-linux-gnu/libc.so.6"
        if (FILE *p = popen("ldconfig -p 2>/dev/null", "r")) {
            char line[1024];
            while (fgets(line, sizeof(line), p)) {
                const char *a = strstr(line, "=> ");
                if (!a) continue;
                std::string path(a + 3);
                while (!path.empty() && (path.back() == '\n' || path.back() == ' ')) path.pop_back();
                ElfFile f;
                if (f.open(path, false) && !f.build_id().empty())
                    system_ids_.emplace(f.build_id(), path);
            }
            pclose(p);
        }
    }
    auto s = system_ids_.find(id);
    if (s != system_ids_.end() && add_file(s->second)) {
        auto it = by_build_id_.find(id);
        if (it != by_build_id_.end()) return it->second.get();
    }
    // A separate debug file (/usr/lib/debug/.build-id/ab/cdef.debug) has the
    // symbols and the program headers, though not the code itself.
    std::string dbg = "/usr/lib/debug/.build-id/" + id.substr(0, 2) + "/" + id.substr(2) + ".debug";
    if (access(dbg.c_str(), R_OK) == 0 && add_file(dbg)) {
        auto it = by_build_id_.find(id);
        if (it != by_build_id_.end()) return it->second.get();
    }
    return nullptr;
}

Frame Symbolizer::from_build_id(const unsigned char build_id[20], uint64_t file_offset,
                                bool return_address) {
    auto it = by_build_id_.find(hex_build_id(build_id));
    if (it == by_build_id_.end()) {
        if (ElfFile *f = find_system(hex_build_id(build_id)))
            return resolve(*f, file_offset, return_address);
    }
    if (it == by_build_id_.end()) {
        Frame f;
        f.file = "build-id " + hex_build_id(build_id).substr(0, 12);
        f.function = "?";
        f.vaddr = file_offset;
        return f;
    }
    return resolve(*it->second, file_offset, return_address);
}

Frame Symbolizer::from_file_offset(const std::string &path, uint64_t file_offset,
                                   bool return_address) {
    ElfFile *f = by_path(path);
    if (!f) {
        Frame fr;
        fr.file = basename_of(path);
        fr.function = "?";
        fr.vaddr = file_offset;
        return fr;
    }
    return resolve(*f, file_offset, return_address);
}

Frame Symbolizer::resolve(ElfFile &f, uint64_t file_offset, bool return_address) {
    Frame fr;
    fr.file = basename_of(f.path());
    fr.function = "?";
    uint64_t vaddr = 0;
    if (!f.offset_to_vaddr(file_offset, vaddr)) {
        fr.vaddr = file_offset;
        return fr;
    }
    fr.vaddr = vaddr;
    // A return address points after the call; the call itself is one byte back.
    uint64_t look = return_address && vaddr ? vaddr - 1 : vaddr;
    uint64_t off = 0;
    if (f.lookup(look, fr.function, off)) {
        if (fr.function.starts_with("_Z")) {
            int status = 0;
            char *d = abi::__cxa_demangle(fr.function.c_str(), nullptr, nullptr, &status);
            if (status == 0 && d) fr.function = d;
            free(d);
        }
        fr.func_offset = vaddr - (look - off);
        fr.known = true;
    }
    if (f.has_lines()) {
        auto key = std::make_pair(f.line_path(), look);
        auto it = line_cache_.find(key);
        if (it == line_cache_.end()) {
            char cmd[1200];
            snprintf(cmd, sizeof(cmd), "addr2line -e %s 0x%" PRIx64 " 2>/dev/null",
                     shell_quote(f.line_path()).c_str(), look);
            std::string out;
            if (FILE *p = popen(cmd, "r")) {
                char buf[512];
                if (fgets(buf, sizeof(buf), p)) out = buf;
                pclose(p);
            }
            while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
            if (size_t d = out.find(" (discriminator"); d != std::string::npos) out.resize(d);
            if (out.empty() || out[0] == '?' || out.find(":?") != std::string::npos ||
                out.ends_with(":0"))
                out.clear();
            else
                out = basename_of(out);
            it = line_cache_.emplace(key, out).first;
        }
        fr.source = it->second;
    }
    return fr;
}

std::string Symbolizer::data_symbol(const ProcessMaps &maps, uint64_t addr) {
    // Load bias of each file = start of its offset-0 mapping minus its first
    // PT_LOAD address; .bss lies past the file-backed pages, so test the
    // address against each file's PT_LOAD memory image instead of the maps.
    for (const ProcessMaps::Map &m : maps.maps()) {
        if (m.offset != 0) continue;
        ElfFile *f = by_path(m.path);
        if (!f) continue;
        uint64_t bias = m.start - f->first_load_vaddr();
        if (addr < bias) continue;
        uint64_t v = addr - bias;
        if (!f->vaddr_loaded(v)) continue;
        std::string name;
        uint64_t off = 0;
        if (!f->lookup_object(v, name, off)) return "";
        if (off) {
            char b[32];
            snprintf(b, sizeof(b), "+0x%" PRIx64, off);
            name += b;
        }
        return name;
    }
    return "";
}

// ---- ProcessMaps ----

bool ProcessMaps::load(pid_t pid) {
    maps_.clear();
    std::ifstream in("/proc/" + std::to_string(pid) + "/maps");
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        // start-end perms offset dev inode path
        uint64_t start, end, offset;
        char perms[8];
        int consumed = 0;
        if (sscanf(line.c_str(), "%" SCNx64 "-%" SCNx64 " %7s %" SCNx64 " %*s %*s %n", &start, &end,
                   perms, &offset, &consumed) < 4)
            continue;
        if (consumed <= 0 || static_cast<size_t>(consumed) >= line.size()) continue;
        std::string path = line.substr(consumed);
        if (path.empty() || path[0] != '/') continue;
        maps_.push_back({start, end, offset, perms[2] == 'x', path});
    }
    return true;
}

bool ProcessMaps::locate(uint64_t addr, std::string &path, uint64_t &file_offset) const {
    for (const Map &m : maps_) {
        if (m.exec && addr >= m.start && addr < m.end) {
            path = m.path;
            file_offset = addr - m.start + m.offset;
            return true;
        }
    }
    return false;
}

}  // namespace pct
