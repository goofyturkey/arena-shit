#include "dartloader/elf_emitter.hpp"
#include "dartloader/translator.hpp"

#include <cstring>
#include <fstream>

namespace dartloader {

namespace {

inline void push16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void push32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

inline void push64(std::vector<uint8_t>& b, uint64_t v) {
    push32(b, static_cast<uint32_t>(v & 0xFFFFFFFFull));
    push32(b, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFull));
}

inline void push_str(std::vector<uint8_t>& b, const std::string& s) {
    push32(b, static_cast<uint32_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
}

inline void pad_to(std::vector<uint8_t>& b, size_t align) {
    while ((b.size() % align) != 0) b.push_back(0);
}

uint32_t elf_hash(const char* name) {
    uint32_t h = 0, g = 0;
    while (*name) {
        h = (h << 4) + static_cast<unsigned char>(*name++);
        g = h & 0xF0000000u;
        if (g) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

struct StrTab {
    std::vector<uint8_t> data{0};
    uint32_t add(const std::string& s) {
        if (s.empty()) return 0;
        uint32_t off = static_cast<uint32_t>(data.size());
        data.insert(data.end(), s.begin(), s.end());
        data.push_back(0);
        return off;
    }
};

struct SymDef {
    std::string name;
    uint64_t value = 0;
    uint64_t size = 0;
    uint16_t shndx = 0;
    uint8_t info = 0; // (bind << 4) | type
};

std::vector<uint8_t> build_sysv_hash(const std::vector<SymDef>& syms) {
    uint32_t nchain = static_cast<uint32_t>(syms.size());
    uint32_t nbucket = std::max<uint32_t>(1, nchain | 1u);
    std::vector<uint32_t> buckets(nbucket, 0);
    std::vector<uint32_t> chains(nchain, 0);
    for (uint32_t i = 1; i < nchain; ++i) {
        uint32_t b = elf_hash(syms[i].name.c_str()) % nbucket;
        chains[i] = buckets[b];
        buckets[b] = i;
    }
    std::vector<uint8_t> out;
    out.reserve((2 + nbucket + nchain) * 4);
    push32(out, nbucket);
    push32(out, nchain);
    for (uint32_t v : buckets) push32(out, v);
    for (uint32_t v : chains) push32(out, v);
    return out;
}

std::vector<uint8_t> build_elf(const CompiledModule& mod, bool is64) {
    constexpr size_t PAGE = 0x1000;
    constexpr uint32_t NUM_PH = 4; // PT_LOAD(RO), PT_LOAD(RX), PT_LOAD(RW/.dynamic), PT_DYNAMIC
    const uint16_t eh_size = is64 ? 64 : 52;
    const uint16_t ph_size = is64 ? 56 : 32;
    const uint16_t sh_size = is64 ? 64 : 40;
    const uint16_t sym_size = is64 ? 24 : 16;

    // Sections:
    // 0: NULL
    // 1: .hash    (PROGBITS/HASH, A)
    // 2: .dynsym  (DYNSYM, A)
    // 3: .dynstr  (STRTAB, A)
    // 4: .rodata  (PROGBITS, A) - JSON manifest payload
    // 5: .text    (PROGBITS, AX) - Linked ARM64/ARM32 code
    // 6: .dynamic (DYNAMIC, WA)
    // 7: .shstrtab(STRTAB)
    StrTab shstr;
    uint32_t sh_hash = shstr.add(".hash");
    uint32_t sh_dynsym = shstr.add(".dynsym");
    uint32_t sh_dynstr = shstr.add(".dynstr");
    uint32_t sh_rodata = shstr.add(".rodata");
    uint32_t sh_text = shstr.add(".text");
    uint32_t sh_dynamic = shstr.add(".dynamic");
    uint32_t sh_shstrtab = shstr.add(".shstrtab");

    std::string manifest_json = module_to_json(mod, false);
    std::vector<uint8_t> rodata(manifest_json.begin(), manifest_json.end());
    rodata.push_back(0);
    std::vector<uint8_t> text = mod.text_blob;
    if (text.empty()) {
        push32(text, is64 ? 0xD503201Fu : 0xE320F000u);
    }

    // Build dynamic symbol list (addresses filled once layout is known).
    std::vector<SymDef> syms;
    syms.push_back(SymDef{"", 0, 0, 0, 0}); // STN_UNDEF
    syms.push_back(SymDef{"dartmod_manifest_json", 0, rodata.size(), 4, static_cast<uint8_t>((1u << 4) | 1u)}); // STB_GLOBAL | STT_OBJECT
    for (const auto& m : mod.methods) {
        if (!m.compiled) continue;
        syms.push_back(SymDef{m.symbol_name, m.linked_offset, m.code.size(), 5, static_cast<uint8_t>((1u << 4) | 2u)}); // STT_FUNC
        if (!m.thunk_code.empty()) {
            syms.push_back(SymDef{m.thunk_symbol_name, m.linked_thunk_offset, m.thunk_code.size(), 5, static_cast<uint8_t>((1u << 4) | 2u)});
        }
    }

    StrTab dynstr;
    std::string soname = "libdartmod_" + sanitize_symbol(mod.assembly_name) + ".so";
    uint32_t soname_off = dynstr.add(soname);
    std::vector<uint32_t> sym_name_offs(syms.size(), 0);
    for (size_t i = 1; i < syms.size(); ++i) {
        sym_name_offs[i] = dynstr.add(syms[i].name);
    }
    auto hash_bytes = build_sysv_hash(syms);

    // Segment 0 (RO, vaddr == offset, starting at 0x0): ELF hdr, phdrs, .hash, .dynsym, .dynstr, .rodata
    size_t cur = eh_size + NUM_PH * ph_size;
    cur = (cur + 7) & ~size_t(7);
    size_t off_hash = cur; cur += hash_bytes.size();
    cur = (cur + 7) & ~size_t(7);
    size_t off_dynsym = cur; cur += syms.size() * sym_size;
    size_t off_dynstr = cur; cur += dynstr.data.size();
    cur = (cur + 15) & ~size_t(15);
    size_t off_rodata = cur; cur += rodata.size();
    size_t seg_ro_end = cur;

    // Segment 1 (RX, page-aligned): .text
    size_t off_text = (seg_ro_end + PAGE - 1) & ~(PAGE - 1);
    size_t seg_rx_end = off_text + text.size();

    // Segment 2 (RW, page-aligned): .dynamic (7 entries + DT_NULL = 8 entries)
    size_t off_dynamic = (seg_rx_end + PAGE - 1) & ~(PAGE - 1);
    const size_t dyn_ent_sz = is64 ? 16 : 8;
    const size_t dyn_size = 8 * dyn_ent_sz;
    size_t seg_rw_end = off_dynamic + dyn_size;

    // Non-alloc section header string table & section header table
    size_t off_shstrtab = seg_rw_end;
    size_t off_shdrs = (off_shstrtab + shstr.data.size() + 7) & ~size_t(7);

    // Patch final symbol virtual addresses
    syms[1].value = off_rodata;
    for (size_t i = 2; i < syms.size(); ++i) {
        syms[i].value += off_text;
    }

    std::vector<uint8_t> out;
    out.reserve(off_shdrs + 8 * sh_size);

    // ELF Identification
    out.push_back(0x7F); out.push_back('E'); out.push_back('L'); out.push_back('F');
    out.push_back(is64 ? 2 : 1); // ELFCLASS64 / ELFCLASS32
    out.push_back(1);            // ELFDATA2LSB
    out.push_back(1);            // EV_CURRENT
    out.push_back(0);            // ELFOSABI_NONE
    for (int i = 0; i < 8; ++i) out.push_back(0);

    push16(out, 3);                      // e_type = ET_DYN
    push16(out, is64 ? 183 : 40);        // e_machine = EM_AARCH64 / EM_ARM
    push32(out, 1);                      // e_version
    uint32_t e_flags = is64 ? 0u : 0x05000200u; // EF_ARM_EABI_VER5 | EF_ARM_ABI_FLOAT_SOFT
    if (is64) {
        push64(out, 0);                  // e_entry
        push64(out, eh_size);            // e_phoff
        push64(out, off_shdrs);          // e_shoff
    } else {
        push32(out, 0);
        push32(out, eh_size);
        push32(out, static_cast<uint32_t>(off_shdrs));
    }
    push32(out, e_flags);
    push16(out, eh_size);
    push16(out, ph_size);
    push16(out, NUM_PH);
    push16(out, sh_size);
    push16(out, 8);                      // e_shnum
    push16(out, 7);                      // e_shstrndx

    auto emit_ph = [&](uint32_t type, uint32_t flags, size_t off, size_t sz, size_t align) {
        if (is64) {
            push32(out, type);
            push32(out, flags);
            push64(out, off);
            push64(out, off);
            push64(out, off);
            push64(out, sz);
            push64(out, sz);
            push64(out, align);
        } else {
            push32(out, type);
            push32(out, static_cast<uint32_t>(off));
            push32(out, static_cast<uint32_t>(off));
            push32(out, static_cast<uint32_t>(off));
            push32(out, static_cast<uint32_t>(sz));
            push32(out, static_cast<uint32_t>(sz));
            push32(out, flags);
            push32(out, static_cast<uint32_t>(align));
        }
    };
    emit_ph(1 /*PT_LOAD*/, 4 /*PF_R*/, 0, seg_ro_end, PAGE);
    emit_ph(1 /*PT_LOAD*/, 5 /*PF_R|PF_X*/, off_text, text.size(), PAGE);
    emit_ph(1 /*PT_LOAD*/, 6 /*PF_R|PF_W*/, off_dynamic, dyn_size, PAGE);
    emit_ph(2 /*PT_DYNAMIC*/, 6 /*PF_R|PF_W*/, off_dynamic, dyn_size, is64 ? 8 : 4);

    pad_to(out, 8);
    out.insert(out.end(), hash_bytes.begin(), hash_bytes.end());
    pad_to(out, 8);
    for (size_t i = 0; i < syms.size(); ++i) {
        if (is64) {
            push32(out, sym_name_offs[i]);
            out.push_back(syms[i].info);
            out.push_back(0);
            push16(out, syms[i].shndx);
            push64(out, syms[i].value);
            push64(out, syms[i].size);
        } else {
            push32(out, sym_name_offs[i]);
            push32(out, static_cast<uint32_t>(syms[i].value));
            push32(out, static_cast<uint32_t>(syms[i].size));
            out.push_back(syms[i].info);
            out.push_back(0);
            push16(out, syms[i].shndx);
        }
    }
    out.insert(out.end(), dynstr.data.begin(), dynstr.data.end());
    pad_to(out, 16);
    out.insert(out.end(), rodata.begin(), rodata.end());

    while (out.size() < off_text) out.push_back(0);
    out.insert(out.end(), text.begin(), text.end());

    while (out.size() < off_dynamic) out.push_back(0);
    auto emit_dyn = [&](uint64_t tag, uint64_t val) {
        if (is64) { push64(out, tag); push64(out, val); }
        else { push32(out, static_cast<uint32_t>(tag)); push32(out, static_cast<uint32_t>(val)); }
    };
    emit_dyn(14 /*DT_SONAME*/, soname_off);
    emit_dyn(4  /*DT_HASH*/, off_hash);
    emit_dyn(5  /*DT_STRTAB*/, off_dynstr);
    emit_dyn(6  /*DT_SYMTAB*/, off_dynsym);
    emit_dyn(10 /*DT_STRSZ*/, dynstr.data.size());
    emit_dyn(11 /*DT_SYMENT*/, sym_size);
    emit_dyn(30 /*DT_FLAGS*/, 0);
    emit_dyn(0  /*DT_NULL*/, 0);

    out.insert(out.end(), shstr.data.begin(), shstr.data.end());
    pad_to(out, 8);

    auto emit_sh = [&](uint32_t name, uint32_t type, uint64_t flags, size_t addr,
                       size_t off, size_t sz, uint32_t link, uint32_t info,
                       size_t align, size_t entsz) {
        if (is64) {
            push32(out, name); push32(out, type);
            push64(out, flags); push64(out, addr); push64(out, off); push64(out, sz);
            push32(out, link); push32(out, info);
            push64(out, align); push64(out, entsz);
        } else {
            push32(out, name); push32(out, type);
            push32(out, static_cast<uint32_t>(flags)); push32(out, static_cast<uint32_t>(addr));
            push32(out, static_cast<uint32_t>(off)); push32(out, static_cast<uint32_t>(sz));
            push32(out, link); push32(out, info);
            push32(out, static_cast<uint32_t>(align)); push32(out, static_cast<uint32_t>(entsz));
        }
    };
    emit_sh(0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    emit_sh(sh_hash, 5 /*SHT_HASH*/, 2 /*A*/, off_hash, off_hash, hash_bytes.size(), 2, 0, 4, 4);
    emit_sh(sh_dynsym, 11 /*SHT_DYNSYM*/, 2 /*A*/, off_dynsym, off_dynsym, syms.size() * sym_size, 3, 1, is64 ? 8 : 4, sym_size);
    emit_sh(sh_dynstr, 3 /*SHT_STRTAB*/, 2 /*A*/, off_dynstr, off_dynstr, dynstr.data.size(), 0, 0, 1, 0);
    emit_sh(sh_rodata, 1 /*SHT_PROGBITS*/, 2 /*A*/, off_rodata, off_rodata, rodata.size(), 0, 0, 16, 0);
    emit_sh(sh_text, 1 /*SHT_PROGBITS*/, 6 /*AX*/, off_text, off_text, text.size(), 0, 0, 16, 0);
    emit_sh(sh_dynamic, 6 /*SHT_DYNAMIC*/, 3 /*WA*/, off_dynamic, off_dynamic, dyn_size, 3, 0, is64 ? 8 : 4, dyn_ent_sz);
    emit_sh(sh_shstrtab, 3 /*SHT_STRTAB*/, 0, 0, off_shstrtab, shstr.data.size(), 0, 0, 1, 0);

    return out;
}

bool write_file_bytes(const std::string& path, const std::vector<uint8_t>& data, std::string* error) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        if (error) *error = "Failed to open output file: " + path;
        return false;
    }
    ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!ofs) {
        if (error) *error = "Failed writing output file: " + path;
        return false;
    }
    return true;
}

} // namespace

std::vector<uint8_t> emit_elf_shared_object(const CompiledModule& mod) {
    return build_elf(mod, mod.arch == Arch::Arm64);
}

bool write_elf_shared_object(const CompiledModule& mod, const std::string& path, std::string* error) {
    return write_file_bytes(path, emit_elf_shared_object(mod), error);
}

std::vector<uint8_t> serialize_dmod(const CompiledModule& mod) {
    std::vector<uint8_t> out;
    push32(out, DMOD_MAGIC);
    push32(out, DMOD_VERSION);
    push32(out, static_cast<uint32_t>(mod.arch));
    push32(out, DARTLOADER_ABI_VERSION);
    push32(out, static_cast<uint32_t>(mod.methods.size()));
    push32(out, static_cast<uint32_t>(mod.text_blob.size()));
    push32(out, static_cast<uint32_t>(mod.relocs.size()));
    push_str(out, mod.assembly_sha256);
    push_str(out, mod.assembly_name);
    push_str(out, module_to_json(mod, false));
    for (const auto& r : mod.relocs) {
        push32(out, r.text_offset);
        push32(out, r.method_index);
        push32(out, static_cast<uint32_t>(r.kind));
    }
    out.insert(out.end(), mod.text_blob.begin(), mod.text_blob.end());
    return out;
}

bool write_dmod(const CompiledModule& mod, const std::string& path, std::string* error) {
    return write_file_bytes(path, serialize_dmod(mod), error);
}

DmodHeaderSummary inspect_dmod(const uint8_t* data, size_t size) {
    DmodHeaderSummary s;
    if (!data || size < 28) return s;
    auto rd32 = [&](size_t off) {
        return static_cast<uint32_t>(data[off]) |
               (static_cast<uint32_t>(data[off + 1]) << 8) |
               (static_cast<uint32_t>(data[off + 2]) << 16) |
               (static_cast<uint32_t>(data[off + 3]) << 24);
    };
    if (rd32(0) != DMOD_MAGIC) return s;
    s.version = rd32(4);
    s.arch = (rd32(8) == 1) ? Arch::Arm32 : Arch::Arm64;
    s.method_count = rd32(16);
    s.text_size = rd32(20);
    s.reloc_count = rd32(24);
    size_t pos = 28;
    auto rd_str = [&](std::string& dst) -> bool {
        if (pos + 4 > size) return false;
        uint32_t len = rd32(pos); pos += 4;
        if (pos + len > size) return false;
        dst.assign(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        return true;
    };
    if (!rd_str(s.sha256) || !rd_str(s.assembly_name)) return s;
    s.valid = true;
    return s;
}

} // namespace dartloader
