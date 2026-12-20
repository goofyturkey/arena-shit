#include "dartloader/pe_clr.hpp"
#include "dartloader/sha256.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace dartloader {

namespace {

inline uint16_t rd16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t rd32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t rd64(const uint8_t* p) {
    return static_cast<uint64_t>(rd32(p)) | (static_cast<uint64_t>(rd32(p + 4)) << 32);
}

bool read_compressed_uint(const uint8_t* data, size_t size, size_t& pos, uint32_t& out) {
    if (pos >= size) return false;
    uint8_t b0 = data[pos++];
    if ((b0 & 0x80u) == 0) {
        out = b0;
        return true;
    }
    if ((b0 & 0xC0u) == 0x80u) {
        if (pos >= size) return false;
        uint8_t b1 = data[pos++];
        out = ((static_cast<uint32_t>(b0) & 0x3Fu) << 8) | b1;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (pos + 3 > size) return false;
        uint8_t b1 = data[pos++];
        uint8_t b2 = data[pos++];
        uint8_t b3 = data[pos++];
        out = ((static_cast<uint32_t>(b0) & 0x1Fu) << 24) |
              (static_cast<uint32_t>(b1) << 16) |
              (static_cast<uint32_t>(b2) << 8) | b3;
        return true;
    }
    return false;
}

std::string to_lower_copy(const std::string& s) {
    std::string r = s;
    for (char& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

std::string utf16le_to_utf8(const uint8_t* data, size_t byte_len) {
    std::string out;
    out.reserve(byte_len / 2);
    for (size_t i = 0; i + 1 < byte_len; i += 2) {
        uint32_t cp = rd16(data + i);
        if (cp >= 0xD800u && cp <= 0xDBFFu && i + 3 < byte_len) {
            uint32_t lo = rd16(data + i + 2);
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                i += 2;
            }
        }
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

struct PeSection {
    uint32_t virtual_size = 0;
    uint32_t virtual_addr = 0;
    uint32_t raw_size = 0;
    uint32_t raw_ptr = 0;
};

struct StreamSlice {
    uint32_t offset = 0;
    uint32_t size = 0;
    bool valid() const { return size > 0; }
};

struct RawTypeRef { uint32_t scope; uint32_t name; uint32_t ns; };
struct RawTypeDef { uint32_t flags; uint32_t name; uint32_t ns; uint32_t extends_ci; uint32_t field_list; uint32_t method_list; };
struct RawField { uint16_t flags; uint32_t name; uint32_t sig; };
struct RawMethodDef { uint32_t rva; uint16_t impl_flags; uint16_t flags; uint32_t name; uint32_t sig; uint32_t param_list; };
struct RawParam { uint16_t flags; uint16_t seq; uint32_t name; };
struct RawMemberRef { uint32_t class_ci; uint32_t name; uint32_t sig; };
struct RawCustomAttr { uint32_t parent_ci; uint32_t type_ci; uint32_t value_blob; };
struct RawStandAloneSig { uint32_t sig_blob; };
struct RawModuleRef { uint32_t name; };
struct RawTypeSpec { uint32_t sig_blob; };
struct RawAssemblyRef { uint16_t maj, min, build, rev; uint32_t name; };
struct RawMethodSpec { uint32_t method_ci; uint32_t inst_blob; };

constexpr uint32_t TBL_MODULE = 0x00;
constexpr uint32_t TBL_TYPEREF = 0x01;
constexpr uint32_t TBL_TYPEDEF = 0x02;
constexpr uint32_t TBL_FIELD = 0x04;
constexpr uint32_t TBL_METHODDEF = 0x06;
constexpr uint32_t TBL_PARAM = 0x08;
constexpr uint32_t TBL_MEMBERREF = 0x0A;
constexpr uint32_t TBL_CUSTOMATTR = 0x0C;
constexpr uint32_t TBL_STANDALONESIG = 0x11;
constexpr uint32_t TBL_MODULEREF = 0x1A;
constexpr uint32_t TBL_TYPESPEC = 0x1B;
constexpr uint32_t TBL_ASSEMBLY = 0x20;
constexpr uint32_t TBL_ASSEMBLYREF = 0x23;
constexpr uint32_t TBL_METHODSPEC = 0x2B;

struct MetadataReader {
    const uint8_t* file = nullptr;
    size_t file_size = 0;
    std::vector<PeSection> sections;
    uint32_t md_root_off = 0;

    StreamSlice strings_s;
    StreamSlice blob_s;
    StreamSlice us_s;
    StreamSlice guid_s;
    StreamSlice tables_s;

    bool wide_str = false;
    bool wide_guid = false;
    bool wide_blob = false;
    std::array<uint32_t, 64> rows{};

    std::string module_name;
    std::string asm_name;
    std::string asm_version;
    std::vector<RawTypeRef> type_refs;
    std::vector<RawTypeDef> type_defs;
    std::vector<RawField> fields;
    std::vector<RawMethodDef> method_defs;
    std::vector<RawParam> params;
    std::vector<RawMemberRef> member_refs;
    std::vector<RawCustomAttr> custom_attrs;
    std::vector<RawStandAloneSig> standalone_sigs;
    std::vector<RawModuleRef> module_refs;
    std::vector<RawTypeSpec> type_specs;
    std::vector<RawAssemblyRef> asm_refs;
    std::vector<RawMethodSpec> method_specs;

    bool rva_to_offset(uint32_t rva, size_t& out) const {
        for (const auto& s : sections) {
            uint32_t span = std::max(s.virtual_size, s.raw_size);
            if (rva >= s.virtual_addr && rva < s.virtual_addr + span) {
                size_t off = static_cast<size_t>(s.raw_ptr) + (rva - s.virtual_addr);
                if (off < file_size) {
                    out = off;
                    return true;
                }
            }
        }
        return false;
    }

    std::string get_string(uint32_t idx) const {
        if (!strings_s.valid() || idx >= strings_s.size) return "";
        size_t base = strings_s.offset + idx;
        size_t end = strings_s.offset + strings_s.size;
        if (base >= file_size || end > file_size) return "";
        size_t cur = base;
        while (cur < end && file[cur] != 0) ++cur;
        return std::string(reinterpret_cast<const char*>(file + base), cur - base);
    }

    bool get_blob(uint32_t idx, const uint8_t*& out_ptr, size_t& out_len) const {
        if (!blob_s.valid() || idx >= blob_s.size) return false;
        size_t pos = idx;
        uint32_t len = 0;
        const uint8_t* heap = file + blob_s.offset;
        if (!read_compressed_uint(heap, blob_s.size, pos, len)) return false;
        if (pos + len > blob_s.size) return false;
        out_ptr = heap + pos;
        out_len = len;
        return true;
    }

    uint32_t tbl_idx_size(uint32_t tbl) const {
        return (tbl < 64 && rows[tbl] >= 65536u) ? 4u : 2u;
    }

    uint32_t coded_idx_size(uint32_t tag_bits, std::initializer_list<uint32_t> tbls) const {
        uint32_t max_rows = 0;
        for (uint32_t t : tbls) {
            if (t < 64) max_rows = std::max(max_rows, rows[t]);
        }
        uint32_t limit = 1u << (16u - tag_bits);
        return max_rows >= limit ? 4u : 2u;
    }

    uint32_t read_idx(size_t& pos, size_t end, uint32_t width) const {
        if (pos + width > end) { pos = end; return 0; }
        uint32_t v = (width == 4) ? rd32(file + pos) : rd16(file + pos);
        pos += width;
        return v;
    }

    uint32_t str_sz() const { return wide_str ? 4u : 2u; }
    uint32_t guid_sz() const { return wide_guid ? 4u : 2u; }
    uint32_t blob_sz() const { return wide_blob ? 4u : 2u; }

    std::string decode_typedef_or_ref(uint32_t ci) const {
        uint32_t tag = ci & 0x3u;
        uint32_t row = ci >> 2u;
        if (row == 0) return "";
        if (tag == 0 && row <= type_defs.size()) {
            const auto& td = type_defs[row - 1];
            auto ns = get_string(td.ns);
            auto nm = get_string(td.name);
            return ns.empty() ? nm : (ns + "." + nm);
        }
        if (tag == 1 && row <= type_refs.size()) {
            const auto& tr = type_refs[row - 1];
            auto ns = get_string(tr.ns);
            auto nm = get_string(tr.name);
            return ns.empty() ? nm : (ns + "." + nm);
        }
        if (tag == 2 && row <= type_specs.size()) {
            const uint8_t* bp = nullptr;
            size_t bl = 0;
            if (get_blob(type_specs[row - 1].sig_blob, bp, bl)) {
                size_t p = 0;
                return parse_type_sig(bp, bl, p, 0).type_name;
            }
            return "TypeSpec#" + std::to_string(row);
        }
        return "";
    }

    std::string decode_resolution_scope(uint32_t ci) const {
        uint32_t tag = ci & 0x3u;
        uint32_t row = ci >> 2u;
        if (row == 0) return "";
        if (tag == 0) return module_name;
        if (tag == 1 && row <= module_refs.size()) return get_string(module_refs[row - 1].name);
        if (tag == 2 && row <= asm_refs.size()) return get_string(asm_refs[row - 1].name);
        if (tag == 3 && row <= type_refs.size()) return get_string(type_refs[row - 1].name);
        return "";
    }

    std::string decode_memberref_parent(uint32_t ci) const {
        uint32_t tag = ci & 0x7u;
        uint32_t row = ci >> 3u;
        if (row == 0) return "";
        if (tag == 0 && row <= type_defs.size()) {
            const auto& td = type_defs[row - 1];
            auto ns = get_string(td.ns);
            auto nm = get_string(td.name);
            return ns.empty() ? nm : (ns + "." + nm);
        }
        if (tag == 1 && row <= type_refs.size()) {
            const auto& tr = type_refs[row - 1];
            auto ns = get_string(tr.ns);
            auto nm = get_string(tr.name);
            return ns.empty() ? nm : (ns + "." + nm);
        }
        if (tag == 2 && row <= module_refs.size()) return get_string(module_refs[row - 1].name);
        if (tag == 4 && row <= type_specs.size()) {
            const uint8_t* bp = nullptr;
            size_t bl = 0;
            if (get_blob(type_specs[row - 1].sig_blob, bp, bl)) {
                size_t p = 0;
                return parse_type_sig(bp, bl, p, 0).type_name;
            }
            return "TypeSpec#" + std::to_string(row);
        }
        return "";
    }

    uint32_t decode_has_custom_attr(uint32_t ci) const {
        static constexpr uint8_t kTags[22] = {
            0x06, 0x04, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x00,
            0x0E, 0x17, 0x14, 0x11, 0x1A, 0x1B, 0x20, 0x23,
            0x26, 0x27, 0x28, 0x2A, 0x2C, 0x2B
        };
        uint32_t tag = ci & 0x1Fu;
        uint32_t row = ci >> 5u;
        if (tag >= 22 || row == 0) return 0;
        return (static_cast<uint32_t>(kTags[tag]) << 24) | row;
    }

    uint32_t decode_custom_attr_type(uint32_t ci) const {
        uint32_t tag = ci & 0x7u;
        uint32_t row = ci >> 3u;
        if (row == 0) return 0;
        if (tag == 2) return (0x06u << 24) | row;
        if (tag == 3) return (0x0Au << 24) | row;
        return 0;
    }

    TypeSig parse_type_sig(const uint8_t* buf, size_t len, size_t& pos, int depth) const {
        TypeSig ts;
        if (depth > 16 || pos >= len) return ts;
        // Skip custom modifiers (CMOD_REQD = 0x1F, CMOD_OPT = 0x20) and PINNED (0x45)
        while (pos < len && (buf[pos] == 0x1Fu || buf[pos] == 0x20u || buf[pos] == 0x45u)) {
            uint8_t mod = buf[pos++];
            if (mod == 0x1Fu || mod == 0x20u) {
                uint32_t tok = 0;
                read_compressed_uint(buf, len, pos, tok);
            }
        }
        if (pos >= len) return ts;
        uint8_t et = buf[pos++];
        ts.element_type = et;
        switch (et) {
            case 0x01: ts.slot = SlotType::Void; ts.type_name = "void"; break;
            case 0x02: ts.slot = SlotType::I32;  ts.type_name = "bool"; break;
            case 0x03: ts.slot = SlotType::I32;  ts.type_name = "char"; break;
            case 0x04: ts.slot = SlotType::I32;  ts.type_name = "sbyte"; break;
            case 0x05: ts.slot = SlotType::I32;  ts.type_name = "byte"; break;
            case 0x06: ts.slot = SlotType::I32;  ts.type_name = "short"; break;
            case 0x07: ts.slot = SlotType::I32;  ts.type_name = "ushort"; break;
            case 0x08: ts.slot = SlotType::I32;  ts.type_name = "int"; break;
            case 0x09: ts.slot = SlotType::I32;  ts.type_name = "uint"; break;
            case 0x0A: ts.slot = SlotType::I64;  ts.type_name = "long"; break;
            case 0x0B: ts.slot = SlotType::I64;  ts.type_name = "ulong"; break;
            case 0x0C: ts.slot = SlotType::F32;  ts.type_name = "float"; break;
            case 0x0D: ts.slot = SlotType::F64;  ts.type_name = "double"; break;
            case 0x0E: ts.slot = SlotType::Ptr;  ts.type_name = "string"; break;
            case 0x0F: { // PTR
                auto inner = parse_type_sig(buf, len, pos, depth + 1);
                ts.slot = SlotType::Ptr;
                ts.type_name = inner.type_name + "*";
                break;
            }
            case 0x10: { // BYREF
                auto inner = parse_type_sig(buf, len, pos, depth + 1);
                ts.slot = SlotType::ByRef;
                ts.is_byref = true;
                ts.type_name = inner.type_name + "&";
                break;
            }
            case 0x11: // VALUETYPE
            case 0x12: { // CLASS
                uint32_t ci = 0;
                read_compressed_uint(buf, len, pos, ci);
                ts.type_name = decode_typedef_or_ref(ci);
                ts.slot = (et == 0x11) ? SlotType::I64 : SlotType::Ptr;
                if (ts.type_name == "System.Boolean" || ts.type_name == "System.Int32" ||
                    ts.type_name == "System.UInt32") ts.slot = SlotType::I32;
                else if (ts.type_name == "System.Single") ts.slot = SlotType::F32;
                else if (ts.type_name == "System.Double") ts.slot = SlotType::F64;
                break;
            }
            case 0x13: // VAR
            case 0x1E: { // MVAR
                uint32_t idx = 0;
                read_compressed_uint(buf, len, pos, idx);
                ts.slot = SlotType::Ptr;
                ts.type_name = (et == 0x13 ? "T" : "M") + std::to_string(idx);
                break;
            }
            case 0x14: { // ARRAY
                auto inner = parse_type_sig(buf, len, pos, depth + 1);
                uint32_t rank = 0, nsizes = 0, nlo = 0, tmp = 0;
                read_compressed_uint(buf, len, pos, rank);
                read_compressed_uint(buf, len, pos, nsizes);
                for (uint32_t i = 0; i < nsizes; ++i) read_compressed_uint(buf, len, pos, tmp);
                read_compressed_uint(buf, len, pos, nlo);
                for (uint32_t i = 0; i < nlo; ++i) read_compressed_uint(buf, len, pos, tmp);
                ts.slot = SlotType::Ptr;
                ts.is_array = true;
                ts.type_name = inner.type_name + "[]";
                break;
            }
            case 0x15: { // GENERICINST
                auto gen = parse_type_sig(buf, len, pos, depth + 1);
                uint32_t argc = 0;
                read_compressed_uint(buf, len, pos, argc);
                std::string name = gen.type_name + "<";
                for (uint32_t i = 0; i < argc && i < 16; ++i) {
                    if (i > 0) name += ", ";
                    name += parse_type_sig(buf, len, pos, depth + 1).type_name;
                }
                name += ">";
                ts.slot = gen.slot;
                ts.type_name = name;
                break;
            }
            case 0x16: ts.slot = SlotType::Ptr; ts.type_name = "TypedReference"; break;
            case 0x18: ts.slot = SlotType::Ptr; ts.type_name = "nint"; break;
            case 0x19: ts.slot = SlotType::Ptr; ts.type_name = "nuint"; break;
            case 0x1B: { // FNPTR
                auto ms = parse_method_sig(buf, len, pos);
                ts.slot = SlotType::Ptr;
                ts.type_name = "fnptr";
                (void)ms;
                break;
            }
            case 0x1C: ts.slot = SlotType::Ptr; ts.type_name = "object"; break;
            case 0x1D: { // SZARRAY
                auto inner = parse_type_sig(buf, len, pos, depth + 1);
                ts.slot = SlotType::Ptr;
                ts.is_array = true;
                ts.type_name = inner.type_name + "[]";
                break;
            }
            default:
                ts.slot = SlotType::Ptr;
                ts.type_name = "et_" + std::to_string(et);
                break;
        }
        return ts;
    }

    MethodSig parse_method_sig(const uint8_t* buf, size_t len, size_t& pos) const {
        MethodSig ms;
        if (pos >= len) return ms;
        uint8_t cc = buf[pos++];
        ms.has_this = (cc & 0x20u) != 0;
        ms.explicit_this = (cc & 0x40u) != 0;
        if ((cc & 0x10u) != 0) {
            read_compressed_uint(buf, len, pos, ms.generic_param_count);
        }
        uint32_t param_count = 0;
        if (!read_compressed_uint(buf, len, pos, param_count)) return ms;
        if (param_count > 128) param_count = 128;
        ms.return_type = parse_type_sig(buf, len, pos, 0);
        ms.params.reserve(param_count);
        for (uint32_t i = 0; i < param_count; ++i) {
            if (pos < len && buf[pos] == 0x41u) ++pos; // SENTINEL
            ms.params.push_back(parse_type_sig(buf, len, pos, 0));
        }
        return ms;
    }

    bool parse_tables(std::string& err) {
        if (!tables_s.valid() || tables_s.offset + 24 > file_size) {
            err = "Missing or truncated #~ metadata table stream";
            return false;
        }
        size_t pos = tables_s.offset;
        size_t end = tables_s.offset + tables_s.size;
        if (end > file_size) {
            err = "Metadata table stream extends past EOF";
            return false;
        }
        // Reserved(4), Major(1), Minor(1), HeapSizes(1), Reserved(1), Valid(8), Sorted(8)
        uint8_t heap_sizes = file[pos + 6];
        wide_str = (heap_sizes & 0x01u) != 0;
        wide_guid = (heap_sizes & 0x02u) != 0;
        wide_blob = (heap_sizes & 0x04u) != 0;
        uint64_t valid_mask = rd64(file + pos + 8);
        pos += 24;

        for (uint32_t t = 0; t < 64; ++t) {
            if ((valid_mask >> t) & 1ull) {
                if (pos + 4 > end) {
                    err = "Truncated metadata table row counts";
                    return false;
                }
                rows[t] = rd32(file + pos);
                pos += 4;
                if (rows[t] > 2000000u) {
                    err = "Implausible metadata row count in table " + std::to_string(t);
                    return false;
                }
            }
        }

        const uint32_t ci_tdr = coded_idx_size(2, {TBL_TYPEDEF, TBL_TYPEREF, TBL_TYPESPEC});
        const uint32_t ci_hc = coded_idx_size(2, {TBL_FIELD, TBL_PARAM, 0x17});
        const uint32_t ci_hca = coded_idx_size(5, {
            0x06, 0x04, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x00,
            0x0E, 0x17, 0x14, 0x11, 0x1A, 0x1B, 0x20, 0x23,
            0x26, 0x27, 0x28, 0x2A, 0x2C, 0x2B
        });
        const uint32_t ci_hfm = coded_idx_size(1, {TBL_FIELD, TBL_PARAM});
        const uint32_t ci_hds = coded_idx_size(2, {TBL_TYPEDEF, TBL_METHODDEF, TBL_ASSEMBLY});
        const uint32_t ci_mrp = coded_idx_size(3, {TBL_TYPEDEF, TBL_TYPEREF, TBL_MODULEREF, TBL_METHODDEF, TBL_TYPESPEC});
        const uint32_t ci_hs = coded_idx_size(1, {0x14, 0x17});
        const uint32_t ci_mdr = coded_idx_size(1, {TBL_METHODDEF, TBL_MEMBERREF});
        const uint32_t ci_mf = coded_idx_size(1, {TBL_FIELD, TBL_METHODDEF});
        const uint32_t ci_impl = coded_idx_size(2, {0x26, TBL_ASSEMBLYREF, 0x27});
        const uint32_t ci_cat = coded_idx_size(3, {TBL_METHODDEF, TBL_MEMBERREF});
        const uint32_t ci_rs = coded_idx_size(2, {TBL_MODULE, TBL_MODULEREF, TBL_ASSEMBLYREF, TBL_TYPEREF});
        const uint32_t ci_tomd = coded_idx_size(1, {TBL_TYPEDEF, TBL_METHODDEF});

        auto skip_rows = [&](uint32_t t, uint32_t row_bytes) {
            size_t total = static_cast<size_t>(rows[t]) * row_bytes;
            pos = std::min(end, pos + total);
        };

        for (uint32_t t = 0; t < 64; ++t) {
            if (rows[t] == 0) continue;
            switch (t) {
                case 0x00: { // Module
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        read_idx(pos, end, 2);
                        uint32_t nm = read_idx(pos, end, str_sz());
                        read_idx(pos, end, guid_sz());
                        read_idx(pos, end, guid_sz());
                        read_idx(pos, end, guid_sz());
                        if (i == 0) module_name = get_string(nm);
                    }
                    break;
                }
                case 0x01: { // TypeRef
                    type_refs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawTypeRef r{};
                        r.scope = read_idx(pos, end, ci_rs);
                        r.name = read_idx(pos, end, str_sz());
                        r.ns = read_idx(pos, end, str_sz());
                        type_refs.push_back(r);
                    }
                    break;
                }
                case 0x02: { // TypeDef
                    type_defs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawTypeDef r{};
                        r.flags = read_idx(pos, end, 4);
                        r.name = read_idx(pos, end, str_sz());
                        r.ns = read_idx(pos, end, str_sz());
                        r.extends_ci = read_idx(pos, end, ci_tdr);
                        r.field_list = read_idx(pos, end, tbl_idx_size(TBL_FIELD));
                        r.method_list = read_idx(pos, end, tbl_idx_size(TBL_METHODDEF));
                        type_defs.push_back(r);
                    }
                    break;
                }
                case 0x03: skip_rows(t, tbl_idx_size(TBL_FIELD)); break; // FieldPtr
                case 0x04: { // Field
                    fields.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawField r{};
                        r.flags = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.name = read_idx(pos, end, str_sz());
                        r.sig = read_idx(pos, end, blob_sz());
                        fields.push_back(r);
                    }
                    break;
                }
                case 0x05: skip_rows(t, tbl_idx_size(TBL_METHODDEF)); break; // MethodPtr
                case 0x06: { // MethodDef
                    method_defs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawMethodDef r{};
                        r.rva = read_idx(pos, end, 4);
                        r.impl_flags = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.flags = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.name = read_idx(pos, end, str_sz());
                        r.sig = read_idx(pos, end, blob_sz());
                        r.param_list = read_idx(pos, end, tbl_idx_size(TBL_PARAM));
                        method_defs.push_back(r);
                    }
                    break;
                }
                case 0x07: skip_rows(t, tbl_idx_size(TBL_PARAM)); break; // ParamPtr
                case 0x08: { // Param
                    params.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawParam r{};
                        r.flags = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.seq = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.name = read_idx(pos, end, str_sz());
                        params.push_back(r);
                    }
                    break;
                }
                case 0x09: skip_rows(t, tbl_idx_size(TBL_TYPEDEF) + ci_tdr); break; // InterfaceImpl
                case 0x0A: { // MemberRef
                    member_refs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawMemberRef r{};
                        r.class_ci = read_idx(pos, end, ci_mrp);
                        r.name = read_idx(pos, end, str_sz());
                        r.sig = read_idx(pos, end, blob_sz());
                        member_refs.push_back(r);
                    }
                    break;
                }
                case 0x0B: skip_rows(t, 2 + ci_hc + blob_sz()); break; // Constant
                case 0x0C: { // CustomAttribute
                    custom_attrs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawCustomAttr r{};
                        r.parent_ci = read_idx(pos, end, ci_hca);
                        r.type_ci = read_idx(pos, end, ci_cat);
                        r.value_blob = read_idx(pos, end, blob_sz());
                        custom_attrs.push_back(r);
                    }
                    break;
                }
                case 0x0D: skip_rows(t, ci_hfm + blob_sz()); break; // FieldMarshal
                case 0x0E: skip_rows(t, 2 + ci_hds + blob_sz()); break; // DeclSecurity
                case 0x0F: skip_rows(t, 2 + 4 + tbl_idx_size(TBL_TYPEDEF)); break; // ClassLayout
                case 0x10: skip_rows(t, 4 + tbl_idx_size(TBL_FIELD)); break; // FieldLayout
                case 0x11: { // StandAloneSig
                    standalone_sigs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        standalone_sigs.push_back(RawStandAloneSig{read_idx(pos, end, blob_sz())});
                    }
                    break;
                }
                case 0x12: skip_rows(t, tbl_idx_size(TBL_TYPEDEF) + tbl_idx_size(0x14)); break; // EventMap
                case 0x13: skip_rows(t, tbl_idx_size(0x14)); break; // EventPtr
                case 0x14: skip_rows(t, 2 + str_sz() + ci_tdr); break; // Event
                case 0x15: skip_rows(t, tbl_idx_size(TBL_TYPEDEF) + tbl_idx_size(0x17)); break; // PropertyMap
                case 0x16: skip_rows(t, tbl_idx_size(0x17)); break; // PropertyPtr
                case 0x17: skip_rows(t, 2 + str_sz() + blob_sz()); break; // Property
                case 0x18: skip_rows(t, 2 + tbl_idx_size(TBL_METHODDEF) + ci_hs); break; // MethodSemantics
                case 0x19: skip_rows(t, tbl_idx_size(TBL_TYPEDEF) + ci_mdr + ci_mdr); break; // MethodImpl
                case 0x1A: { // ModuleRef
                    module_refs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        module_refs.push_back(RawModuleRef{read_idx(pos, end, str_sz())});
                    }
                    break;
                }
                case 0x1B: { // TypeSpec
                    type_specs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        type_specs.push_back(RawTypeSpec{read_idx(pos, end, blob_sz())});
                    }
                    break;
                }
                case 0x1C: skip_rows(t, 2 + ci_mf + str_sz() + tbl_idx_size(TBL_MODULEREF)); break; // ImplMap
                case 0x1D: skip_rows(t, 4 + tbl_idx_size(TBL_FIELD)); break; // FieldRVA
                case 0x20: { // Assembly
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        read_idx(pos, end, 4); // HashAlgId
                        uint32_t maj = read_idx(pos, end, 2);
                        uint32_t min = read_idx(pos, end, 2);
                        uint32_t bld = read_idx(pos, end, 2);
                        uint32_t rev = read_idx(pos, end, 2);
                        read_idx(pos, end, 4); // Flags
                        read_idx(pos, end, blob_sz()); // PublicKey
                        uint32_t nm = read_idx(pos, end, str_sz());
                        read_idx(pos, end, str_sz()); // Culture
                        if (i == 0) {
                            asm_name = get_string(nm);
                            asm_version = std::to_string(maj) + "." + std::to_string(min) + "." +
                                          std::to_string(bld) + "." + std::to_string(rev);
                        }
                    }
                    break;
                }
                case 0x21: skip_rows(t, 4); break;
                case 0x22: skip_rows(t, 12); break;
                case 0x23: { // AssemblyRef
                    asm_refs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawAssemblyRef r{};
                        r.maj = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.min = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.build = static_cast<uint16_t>(read_idx(pos, end, 2));
                        r.rev = static_cast<uint16_t>(read_idx(pos, end, 2));
                        read_idx(pos, end, 4); // Flags
                        read_idx(pos, end, blob_sz()); // PublicKeyOrToken
                        r.name = read_idx(pos, end, str_sz());
                        read_idx(pos, end, str_sz()); // Culture
                        read_idx(pos, end, blob_sz()); // HashValue
                        asm_refs.push_back(r);
                    }
                    break;
                }
                case 0x24: skip_rows(t, 4 + tbl_idx_size(TBL_ASSEMBLYREF)); break;
                case 0x25: skip_rows(t, 12 + tbl_idx_size(TBL_ASSEMBLYREF)); break;
                case 0x26: skip_rows(t, 4 + str_sz() + blob_sz()); break; // File
                case 0x27: skip_rows(t, 4 + 4 + str_sz() + str_sz() + ci_impl); break; // ExportedType
                case 0x28: skip_rows(t, 4 + 4 + str_sz() + ci_impl); break; // ManifestResource
                case 0x29: skip_rows(t, tbl_idx_size(TBL_TYPEDEF) * 2); break; // NestedClass
                case 0x2A: skip_rows(t, 2 + 2 + ci_tomd + str_sz()); break; // GenericParam
                case 0x2B: { // MethodSpec
                    method_specs.reserve(rows[t]);
                    for (uint32_t i = 0; i < rows[t]; ++i) {
                        RawMethodSpec r{};
                        r.method_ci = read_idx(pos, end, ci_mdr);
                        r.inst_blob = read_idx(pos, end, blob_sz());
                        method_specs.push_back(r);
                    }
                    break;
                }
                case 0x2C: skip_rows(t, tbl_idx_size(0x2A) + ci_tdr); break; // GenericParamConstraint
                default:
                    // Ignore unknown/PDB-only metadata tables beyond 0x2C
                    break;
            }
        }
        return true;
    }
};

bool read_ser_string(const uint8_t* buf, size_t len, size_t& pos, std::string& out) {
    if (pos >= len) return false;
    if (buf[pos] == 0xFFu) {
        ++pos;
        out.clear();
        return true;
    }
    uint32_t slen = 0;
    if (!read_compressed_uint(buf, len, pos, slen)) return false;
    if (pos + slen > len) return false;
    out.assign(reinterpret_cast<const char*>(buf + pos), slen);
    pos += slen;
    return true;
}

void decode_custom_attribute_blob(CustomAttrInfo& ca) {
    const auto& b = ca.raw_blob;
    if (b.size() < 2 || rd16(b.data()) != 0x0001u) return; // Prolog 0x0001
    size_t pos = 2;

    for (const auto& p : ca.ctor_sig.params) {
        if (pos >= b.size()) break;
        if (p.element_type == 0x0E || p.type_name == "System.Type" || p.type_name == "string") {
            std::string s;
            if (!read_ser_string(b.data(), b.size(), pos, s)) break;
            ca.raw_string_args.push_back(s);
            ca.fixed_args.push_back(s);
        } else if (p.element_type == 0x02) { // bool
            uint8_t v = b[pos++];
            ca.raw_int_args.push_back(v);
            ca.fixed_args.push_back(v ? "true" : "false");
        } else if (p.element_type == 0x04 || p.element_type == 0x05) { // i1/u1
            int64_t v = (p.element_type == 0x04) ? static_cast<int8_t>(b[pos++]) : b[pos++];
            ca.raw_int_args.push_back(v);
            ca.fixed_args.push_back(std::to_string(v));
        } else if (p.element_type == 0x06 || p.element_type == 0x07) { // i2/u2
            if (pos + 2 > b.size()) break;
            int64_t v = (p.element_type == 0x06) ? static_cast<int16_t>(rd16(b.data() + pos)) : rd16(b.data() + pos);
            pos += 2;
            ca.raw_int_args.push_back(v);
            ca.fixed_args.push_back(std::to_string(v));
        } else if (p.element_type == 0x08 || p.element_type == 0x09 ||
                   p.type_name.find("MethodType") != std::string::npos ||
                   p.type_name.find("ArgumentType") != std::string::npos) { // i4/u4/enum
            if (pos + 4 > b.size()) break;
            int64_t v = (p.element_type == 0x09) ? static_cast<int64_t>(rd32(b.data() + pos))
                                                 : static_cast<int32_t>(rd32(b.data() + pos));
            pos += 4;
            ca.raw_int_args.push_back(v);
            ca.fixed_args.push_back(std::to_string(v));
        } else if (p.element_type == 0x0A || p.element_type == 0x0B) { // i8/u8
            if (pos + 8 > b.size()) break;
            int64_t v = static_cast<int64_t>(rd64(b.data() + pos));
            pos += 8;
            ca.raw_int_args.push_back(v);
            ca.fixed_args.push_back(std::to_string(v));
        } else if (p.element_type == 0x1D) { // SZARRAY (e.g. string[] or Type[])
            if (pos + 4 > b.size()) break;
            uint32_t count = rd32(b.data() + pos);
            pos += 4;
            if (count == 0xFFFFFFFFu) {
                ca.fixed_args.push_back("[]");
                continue;
            }
            std::string joined;
            for (uint32_t i = 0; i < count && i < 32 && pos < b.size(); ++i) {
                std::string elem;
                if (!read_ser_string(b.data(), b.size(), pos, elem)) break;
                if (i > 0) joined += ",";
                joined += elem;
                ca.raw_string_args.push_back(elem);
            }
            ca.fixed_args.push_back("[" + joined + "]");
        } else {
            break;
        }
    }

    // Named args
    if (pos + 2 <= b.size()) {
        uint16_t num_named = rd16(b.data() + pos);
        pos += 2;
        for (uint16_t i = 0; i < num_named && pos + 2 <= b.size(); ++i) {
            uint8_t kind = b[pos++]; // 0x53 field, 0x54 property
            uint8_t ft = b[pos++];
            (void)kind;
            std::string enum_type;
            if (ft == 0x55u) read_ser_string(b.data(), b.size(), pos, enum_type);
            std::string name;
            if (!read_ser_string(b.data(), b.size(), pos, name)) break;
            std::string val;
            if (ft == 0x0Eu || ft == 0x50u) {
                if (!read_ser_string(b.data(), b.size(), pos, val)) break;
            } else if (ft == 0x08u || ft == 0x09u || ft == 0x55u) {
                if (pos + 4 > b.size()) break;
                val = std::to_string(static_cast<int32_t>(rd32(b.data() + pos)));
                pos += 4;
            } else if (ft == 0x02u || ft == 0x04u || ft == 0x05u) {
                if (pos + 1 > b.size()) break;
                val = std::to_string(b[pos++]);
            } else {
                break;
            }
            ca.named_args.emplace_back(name, val);
        }
    }
}

std::string strip_assembly_qual(const std::string& type_name) {
    auto comma = type_name.find(',');
    std::string r = (comma == std::string::npos) ? type_name : type_name.substr(0, comma);
    while (!r.empty() && r.back() == ' ') r.pop_back();
    return r;
}

bool attr_matches(const std::string& full_attr, const std::string& short_name) {
    if (full_attr == short_name || full_attr == short_name + "Attribute") return true;
    auto dot = full_attr.rfind('.');
    std::string leaf = (dot == std::string::npos) ? full_attr : full_attr.substr(dot + 1);
    return leaf == short_name || leaf == short_name + "Attribute";
}

std::string method_type_from_enum(int64_t v) {
    switch (v) {
        case 0: return "Normal";
        case 1: return "Getter";
        case 2: return "Setter";
        case 3: return "Constructor";
        case 4: return "StaticConstructor";
        default: return "Normal";
    }
}

void extract_melon_and_harmony(ClrAssembly& a) {
    for (const auto& ref : a.assembly_refs) {
        auto lr = to_lower_copy(ref);
        if (lr.find("bloonstd6modhelper") != std::string::npos ||
            lr.find("btd_mod_helper") != std::string::npos ||
            lr.find("btd6modhelper") != std::string::npos) {
            a.uses_btd_mod_helper = true;
        }
    }

    // Track HarmonyPatch attributes on both classes (TypeDef) and methods (MethodDef)
    struct PatchTargetSpec {
        std::string target_type;
        std::string target_method;
        std::string method_type;
        std::vector<std::string> arg_types;
    };
    std::unordered_map<uint32_t, PatchTargetSpec> class_patch_specs;
    std::unordered_map<uint32_t, PatchTargetSpec> method_patch_specs;
    std::unordered_map<uint32_t, HarmonyPatchKind> method_patch_kind;
    std::unordered_map<uint32_t, int32_t> method_patch_prio;
    std::unordered_set<uint32_t> harmony_classes;

    for (const auto& ca : a.custom_attributes) {
        uint8_t parent_tbl = static_cast<uint8_t>((ca.parent_token >> 24) & 0xFFu);
        if (parent_tbl == TBL_ASSEMBLY) {
            if (attr_matches(ca.attr_type, "MelonInfo")) {
                a.melon.found = true;
                if (ca.fixed_args.size() >= 1) a.melon.system_type = strip_assembly_qual(ca.fixed_args[0]);
                if (ca.fixed_args.size() >= 2) a.melon.name = ca.fixed_args[1];
                if (ca.fixed_args.size() >= 3) a.melon.version = ca.fixed_args[2];
                if (ca.fixed_args.size() >= 4) a.melon.author = ca.fixed_args[3];
                if (ca.fixed_args.size() >= 5) a.melon.download_link = ca.fixed_args[4];
            } else if (attr_matches(ca.attr_type, "MelonGame")) {
                MelonGameTarget gt;
                if (ca.fixed_args.size() >= 1) gt.developer = ca.fixed_args[0];
                if (ca.fixed_args.size() >= 2) gt.name = ca.fixed_args[1];
                if (!gt.developer.empty() || !gt.name.empty()) {
                    a.melon.games.push_back(gt);
                }
            } else if (attr_matches(ca.attr_type, "MelonPriority")) {
                if (!ca.raw_int_args.empty()) {
                    a.melon.priority = static_cast<int32_t>(ca.raw_int_args[0]);
                }
            } else if (attr_matches(ca.attr_type, "MelonColor")) {
                if (ca.raw_int_args.size() >= 4) {
                    char buf[16];
                    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X",
                                  static_cast<unsigned>(ca.raw_int_args[0] & 0xFF),
                                  static_cast<unsigned>(ca.raw_int_args[1] & 0xFF),
                                  static_cast<unsigned>(ca.raw_int_args[2] & 0xFF),
                                  static_cast<unsigned>(ca.raw_int_args[3] & 0xFF));
                    a.melon.color_hex = buf;
                }
            } else if (attr_matches(ca.attr_type, "VerifyLoaderVersion")) {
                if (ca.raw_int_args.size() >= 3) {
                    a.melon.verify_loader_version = std::to_string(ca.raw_int_args[0]) + "." +
                                                    std::to_string(ca.raw_int_args[1]) + "." +
                                                    std::to_string(ca.raw_int_args[2]);
                } else if (!ca.fixed_args.empty()) {
                    a.melon.verify_loader_version = ca.fixed_args[0];
                }
            } else if (attr_matches(ca.attr_type, "MelonAdditionalDependencies")) {
                for (const auto& s : ca.raw_string_args) {
                    if (!s.empty()) a.melon.additional_dependencies.push_back(s);
                }
            } else if (attr_matches(ca.attr_type, "MelonOptionalDependencies")) {
                for (const auto& s : ca.raw_string_args) {
                    if (!s.empty()) a.melon.optional_dependencies.push_back(s);
                }
            }
        } else if (parent_tbl == TBL_TYPEDEF || parent_tbl == TBL_METHODDEF) {
            if (attr_matches(ca.attr_type, "HarmonyPatch")) {
                PatchTargetSpec& spec = (parent_tbl == TBL_TYPEDEF)
                                            ? class_patch_specs[ca.parent_token]
                                            : method_patch_specs[ca.parent_token];
                if (parent_tbl == TBL_TYPEDEF) harmony_classes.insert(ca.parent_token);
                for (size_t i = 0; i < ca.fixed_args.size() && i < ca.ctor_sig.params.size(); ++i) {
                    const auto& pt = ca.ctor_sig.params[i];
                    const auto& val = ca.fixed_args[i];
                    if (pt.type_name == "System.Type") {
                        spec.target_type = strip_assembly_qual(val);
                    } else if (pt.type_name.find("MethodType") != std::string::npos) {
                        spec.method_type = method_type_from_enum(std::strtoll(val.c_str(), nullptr, 10));
                    } else if (pt.type_name == "string" || pt.element_type == 0x0E) {
                        if (spec.target_type.empty() && ca.ctor_sig.params.size() >= 2 &&
                            ca.ctor_sig.params[0].element_type == 0x0E && i == 0) {
                            spec.target_type = val;
                        } else if (spec.target_method.empty()) {
                            spec.target_method = val;
                        }
                    } else if (pt.element_type == 0x1D && val.size() >= 2 && val.front() == '[') {
                        std::string inner = val.substr(1, val.size() - 2);
                        size_t start = 0;
                        while (start < inner.size()) {
                            auto comma = inner.find(',', start);
                            std::string part = (comma == std::string::npos) ? inner.substr(start)
                                                                            : inner.substr(start, comma - start);
                            if (!part.empty()) spec.arg_types.push_back(strip_assembly_qual(part));
                            if (comma == std::string::npos) break;
                            start = comma + 1;
                        }
                    }
                }
            } else if (parent_tbl == TBL_METHODDEF) {
                if (attr_matches(ca.attr_type, "HarmonyPrefix")) method_patch_kind[ca.parent_token] = HarmonyPatchKind::Prefix;
                else if (attr_matches(ca.attr_type, "HarmonyPostfix")) method_patch_kind[ca.parent_token] = HarmonyPatchKind::Postfix;
                else if (attr_matches(ca.attr_type, "HarmonyTranspiler")) method_patch_kind[ca.parent_token] = HarmonyPatchKind::Transpiler;
                else if (attr_matches(ca.attr_type, "HarmonyFinalizer")) method_patch_kind[ca.parent_token] = HarmonyPatchKind::Finalizer;
                else if (attr_matches(ca.attr_type, "HarmonyPriority") && !ca.raw_int_args.empty()) {
                    method_patch_prio[ca.parent_token] = static_cast<int32_t>(ca.raw_int_args[0]);
                }
            }
        }
    }

    static const std::unordered_set<std::string> kLifecycle = {
        "OnInitializeMelon", "OnLateInitializeMelon", "OnEarlyInitializeMelon",
        "OnApplicationStart", "OnApplicationLateStart", "OnApplicationEarlyStart",
        "OnUpdate", "OnFixedUpdate", "OnLateUpdate", "OnGUI",
        "OnSceneWasLoaded", "OnSceneWasInitialized", "OnSceneWasUnloaded",
        "OnApplicationQuit", "OnDeinitializeMelon",
        "OnPreferencesSaved", "OnPreferencesLoaded",
        "OnMainMenu", "OnTitleScreen", "OnMatchStart", "OnMatchEnd",
        "OnRoundStart", "OnRoundEnd", "OnNewGameModel", "OnTowerCreated",
        "OnTowerUpgraded", "OnTowerSold", "OnTowerSelected",
        "OnCashAdded", "OnCashRemoved", "OnLivesLost",
        "OnBloonCreated", "OnBloonPopped", "OnWeaponFire",
        "OnProjectileCreated", "OnRestart", "OnGameObjectsReset", "Register"
    };

    for (const auto& td : a.type_defs) {
        if (td.base_type.find("MelonMod") != std::string::npos ||
            td.base_type.find("BloonsTD6Mod") != std::string::npos ||
            td.full_name() == a.melon.system_type) {
            if (td.base_type.find("BloonsTD6Mod") != std::string::npos) {
                a.uses_btd_mod_helper = true;
            }
            if (a.main_mod_type.empty() || td.full_name() == a.melon.system_type) {
                a.main_mod_type = td.full_name();
            }
            for (uint32_t mi : td.method_indices) {
                const auto& m = a.methods[mi];
                if (kLifecycle.count(m.name)) {
                    a.lifecycle_hooks.push_back(m.name);
                }
            }
        }

        bool is_harmony_cls = harmony_classes.count(td.token) != 0;
        PatchTargetSpec cls_spec;
        if (auto it = class_patch_specs.find(td.token); it != class_patch_specs.end()) {
            cls_spec = it->second;
        }
        for (uint32_t mi : td.method_indices) {
            const auto& m = a.methods[mi];
            HarmonyPatchKind kind = HarmonyPatchKind::Unknown;
            if (auto it = method_patch_kind.find(m.token); it != method_patch_kind.end()) {
                kind = it->second;
            } else if (is_harmony_cls || method_patch_specs.count(m.token)) {
                if (m.name == "Prefix") kind = HarmonyPatchKind::Prefix;
                else if (m.name == "Postfix") kind = HarmonyPatchKind::Postfix;
                else if (m.name == "Transpiler") kind = HarmonyPatchKind::Transpiler;
                else if (m.name == "Finalizer") kind = HarmonyPatchKind::Finalizer;
            }
            if (kind == HarmonyPatchKind::Unknown) continue;
            PatchTargetSpec spec = cls_spec;
            if (auto it = method_patch_specs.find(m.token); it != method_patch_specs.end()) {
                if (!it->second.target_type.empty()) spec.target_type = it->second.target_type;
                if (!it->second.target_method.empty()) spec.target_method = it->second.target_method;
                if (!it->second.method_type.empty()) spec.method_type = it->second.method_type;
                if (!it->second.arg_types.empty()) spec.arg_types = it->second.arg_types;
            }
            if (spec.method_type == "Getter" && !spec.target_method.empty() &&
                spec.target_method.rfind("get_", 0) != 0) {
                spec.target_method = "get_" + spec.target_method;
            } else if (spec.method_type == "Setter" && !spec.target_method.empty() &&
                       spec.target_method.rfind("set_", 0) != 0) {
                spec.target_method = "set_" + spec.target_method;
            } else if (spec.method_type == "Constructor" && spec.target_method.empty()) {
                spec.target_method = ".ctor";
            }
            HarmonyPatchInfo pi;
            pi.patch_class = td.full_name();
            pi.patch_method = m.name;
            pi.patch_method_token = m.token;
            pi.patch_method_index = mi;
            pi.kind = kind;
            pi.target_type = spec.target_type;
            pi.target_method = spec.target_method;
            pi.method_type = spec.method_type.empty() ? "Normal" : spec.method_type;
            pi.arg_types = spec.arg_types;
            if (auto it = method_patch_prio.find(m.token); it != method_patch_prio.end()) {
                pi.priority = it->second;
            }
            if (kind == HarmonyPatchKind::Transpiler) {
                a.warnings.push_back("Harmony transpiler '" + m.full_name() +
                                     "' cannot be executed natively against compiled IL2CPP without IL rewriting.");
            }
            a.harmony_patches.push_back(std::move(pi));
        }
    }

    if (!a.melon.found) {
        a.warnings.push_back("No [assembly: MelonInfo(...)] attribute found; may be a library dependency rather than a MelonLoader mod.");
    } else if (!a.melon.targets_btd6()) {
        a.warnings.push_back("Mod does not declare [MelonGame(\"Ninja Kiwi\", \"BloonsTD6\")].");
    }
    if (a.uses_btd_mod_helper) {
        a.warnings.push_back("Mod references BloonsTD6ModHelper; complex helper APIs (AssetBundles, LINQ, dynamic UI builders) require the runtime shim.");
    }
}

} // namespace

bool MelonInfo::targets_btd6() const {
    if (games.empty()) return true; // Universal MelonMod
    for (const auto& g : games) {
        auto dev = to_lower_copy(g.developer);
        auto nm = to_lower_copy(g.name);
        if ((dev.find("ninja kiwi") != std::string::npos || dev.find("ninjakiwi") != std::string::npos || dev.empty()) &&
            (nm.find("bloonstd6") != std::string::npos || nm.find("bloons td 6") != std::string::npos || nm.empty())) {
            return true;
        }
    }
    return false;
}

std::string ClrAssembly::read_user_string(uint32_t token) const {
    if ((token >> 24) != 0x70u) return "";
    uint32_t idx = token & 0x00FFFFFFu;
    if (idx == 0 || idx >= us_heap.size()) return "";
    size_t pos = idx;
    uint32_t len = 0;
    if (!read_compressed_uint(us_heap.data(), us_heap.size(), pos, len)) return "";
    if (len == 0 || pos + len > us_heap.size()) return "";
    // Trailing terminal byte is 0x00 or 0x01 in ECMA-335 #US
    size_t char_bytes = (len % 2 == 1) ? (len - 1) : len;
    return utf16le_to_utf8(us_heap.data() + pos, char_bytes);
}

const MethodDefInfo* ClrAssembly::find_method_by_token(uint32_t token, uint32_t* out_index) const {
    if ((token >> 24) != TBL_METHODDEF) return nullptr;
    uint32_t row = token & 0x00FFFFFFu;
    if (row == 0 || row > methods.size()) return nullptr;
    if (out_index) *out_index = row - 1;
    return &methods[row - 1];
}

const MemberRefInfo* ClrAssembly::find_member_ref_by_token(uint32_t token) const {
    if ((token >> 24) != TBL_MEMBERREF) return nullptr;
    uint32_t row = token & 0x00FFFFFFu;
    if (row == 0 || row > member_refs.size()) return nullptr;
    return &member_refs[row - 1];
}

const FieldDefInfo* ClrAssembly::find_field_by_token(uint32_t token) const {
    if ((token >> 24) != TBL_FIELD) return nullptr;
    uint32_t row = token & 0x00FFFFFFu;
    if (row == 0 || row > fields.size()) return nullptr;
    return &fields[row - 1];
}

const TypeDefInfo* ClrAssembly::find_type_def_by_token(uint32_t token) const {
    if ((token >> 24) != TBL_TYPEDEF) return nullptr;
    uint32_t row = token & 0x00FFFFFFu;
    if (row == 0 || row > type_defs.size()) return nullptr;
    return &type_defs[row - 1];
}

const TypeRefInfo* ClrAssembly::find_type_ref_by_token(uint32_t token) const {
    if ((token >> 24) != TBL_TYPEREF) return nullptr;
    uint32_t row = token & 0x00FFFFFFu;
    if (row == 0 || row > type_refs.size()) return nullptr;
    return &type_refs[row - 1];
}

std::string ClrAssembly::describe_token(uint32_t token) const {
    if (auto* m = find_method_by_token(token)) return m->full_name();
    if (auto* mr = find_member_ref_by_token(token)) return mr->full_name();
    if (auto* f = find_field_by_token(token)) return f->owner_full_name + "::" + f->name;
    if (auto* td = find_type_def_by_token(token)) return td->full_name();
    if (auto* tr = find_type_ref_by_token(token)) return tr->full_name();
    if ((token >> 24) == 0x70u) return "\"" + read_user_string(token) + "\"";
    char buf[24];
    std::snprintf(buf, sizeof(buf), "0x%08X", token);
    return buf;
}

ParseResult parse_clr_assembly(const uint8_t* data, size_t size, const std::string& path_hint) {
    ParseResult res;
    if (!data || size < 0x80) {
        res.error = "File too small to be a valid PE/.NET assembly";
        return res;
    }
    if (data[0] != 'M' || data[1] != 'Z') {
        res.error = "Missing MZ DOS header signature";
        return res;
    }
    uint32_t pe_off = rd32(data + 0x3C);
    if (pe_off + 24 > size || std::memcmp(data + pe_off, "PE\0\0", 4) != 0) {
        res.error = "Missing or out-of-bounds PE signature";
        return res;
    }
    uint16_t num_sections = rd16(data + pe_off + 6);
    uint16_t opt_size = rd16(data + pe_off + 20);
    size_t opt_off = pe_off + 24;
    if (opt_off + opt_size > size || opt_size < 96) {
        res.error = "Truncated PE optional header";
        return res;
    }
    uint16_t magic = rd16(data + opt_off);
    bool is_pe32_plus = false;
    size_t dd_off = 0;
    if (magic == 0x010Bu) {
        is_pe32_plus = false;
        dd_off = opt_off + 96;
    } else if (magic == 0x020Bu) {
        is_pe32_plus = true;
        dd_off = opt_off + 112;
    } else {
        res.error = "Unsupported PE optional header magic";
        return res;
    }
    if (dd_off + 15 * 8 > opt_off + opt_size) {
        res.error = "PE optional header missing CLR runtime data directory (#14)";
        return res;
    }
    uint32_t clr_rva = rd32(data + dd_off + 14 * 8);
    uint32_t clr_size = rd32(data + dd_off + 14 * 8 + 4);
    if (clr_rva == 0 || clr_size < 72) {
        res.error = "PE binary does not contain a .NET CLR runtime header";
        return res;
    }

    MetadataReader mr;
    mr.file = data;
    mr.file_size = size;
    size_t sec_off = opt_off + opt_size;
    if (sec_off + static_cast<size_t>(num_sections) * 40 > size) {
        res.error = "Truncated PE section headers";
        return res;
    }
    for (uint16_t i = 0; i < num_sections; ++i) {
        const uint8_t* sp = data + sec_off + i * 40;
        PeSection s;
        s.virtual_size = rd32(sp + 8);
        s.virtual_addr = rd32(sp + 12);
        s.raw_size = rd32(sp + 16);
        s.raw_ptr = rd32(sp + 20);
        mr.sections.push_back(s);
    }

    size_t clr_off = 0;
    if (!mr.rva_to_offset(clr_rva, clr_off) || clr_off + 72 > size) {
        res.error = "Invalid CLR runtime header RVA";
        return res;
    }
    uint32_t md_rva = rd32(data + clr_off + 8);
    uint32_t md_size = rd32(data + clr_off + 12);
    uint32_t clr_flags = rd32(data + clr_off + 16);
    uint32_t entry_tok = rd32(data + clr_off + 20);
    if (md_rva == 0 || md_size < 20) {
        res.error = "Missing CLR metadata directory";
        return res;
    }

    size_t md_off = 0;
    if (!mr.rva_to_offset(md_rva, md_off) || md_off + 20 > size) {
        res.error = "Invalid CLR metadata RVA";
        return res;
    }
    if (rd32(data + md_off) != 0x424A5342u) { // "BSJB"
        res.error = "Missing BSJB CLR metadata signature";
        return res;
    }
    mr.md_root_off = static_cast<uint32_t>(md_off);
    uint32_t ver_len = rd32(data + md_off + 12);
    if (md_off + 16 + ver_len + 4 > size) {
        res.error = "Truncated CLR metadata version string";
        return res;
    }
    std::string rt_ver(reinterpret_cast<const char*>(data + md_off + 16), ver_len);
    while (!rt_ver.empty() && rt_ver.back() == '\0') rt_ver.pop_back();

    size_t sh_pos = md_off + 16 + ver_len;
    uint16_t num_streams = rd16(data + sh_pos + 2);
    sh_pos += 4;

    for (uint16_t i = 0; i < num_streams; ++i) {
        if (sh_pos + 8 > size) break;
        uint32_t s_off = rd32(data + sh_pos);
        uint32_t s_sz = rd32(data + sh_pos + 4);
        sh_pos += 8;
        size_t name_start = sh_pos;
        while (sh_pos < size && data[sh_pos] != 0) ++sh_pos;
        std::string sname(reinterpret_cast<const char*>(data + name_start), sh_pos - name_start);
        ++sh_pos;
        while ((sh_pos - md_off) % 4 != 0 && sh_pos < size) ++sh_pos;

        StreamSlice sl{static_cast<uint32_t>(md_off + s_off), s_sz};
        if (static_cast<size_t>(sl.offset) + sl.size > size) continue;
        if (sname == "#~" || sname == "#-") mr.tables_s = sl;
        else if (sname == "#Strings") mr.strings_s = sl;
        else if (sname == "#Blob") mr.blob_s = sl;
        else if (sname == "#US") mr.us_s = sl;
        else if (sname == "#GUID") mr.guid_s = sl;
    }

    if (!mr.parse_tables(res.error)) {
        return res;
    }

    ClrAssembly& a = res.assembly;
    a.file_path = path_hint;
    a.sha256 = sha256_hex(data, size);
    a.assembly_name = mr.asm_name.empty() ? mr.module_name : mr.asm_name;
    a.assembly_version = mr.asm_version;
    a.runtime_version = rt_ver;
    a.is_pe32_plus = is_pe32_plus;
    a.clr_flags = clr_flags;
    a.entry_point_token = entry_tok;

    if (mr.us_s.valid()) {
        a.us_heap.assign(data + mr.us_s.offset, data + mr.us_s.offset + mr.us_s.size);
    }

    for (const auto& ar : mr.asm_refs) {
        a.assembly_refs.push_back(mr.get_string(ar.name));
    }

    for (size_t i = 0; i < mr.type_refs.size(); ++i) {
        TypeRefInfo tr;
        tr.row_index = static_cast<uint32_t>(i + 1);
        tr.token = (TBL_TYPEREF << 24) | tr.row_index;
        tr.scope = mr.decode_resolution_scope(mr.type_refs[i].scope);
        tr.ns = mr.get_string(mr.type_refs[i].ns);
        tr.name = mr.get_string(mr.type_refs[i].name);
        a.type_refs.push_back(std::move(tr));
    }

    a.fields.reserve(mr.fields.size());
    for (size_t i = 0; i < mr.fields.size(); ++i) {
        FieldDefInfo fi;
        fi.row_index = static_cast<uint32_t>(i + 1);
        fi.token = (TBL_FIELD << 24) | fi.row_index;
        fi.flags = mr.fields[i].flags;
        fi.name = mr.get_string(mr.fields[i].name);
        const uint8_t* bp = nullptr;
        size_t bl = 0;
        if (mr.get_blob(mr.fields[i].sig, bp, bl) && bl >= 2 && bp[0] == 0x06u) {
            size_t p = 1;
            fi.type = mr.parse_type_sig(bp, bl, p, 0);
        }
        a.fields.push_back(std::move(fi));
    }

    a.methods.reserve(mr.method_defs.size());
    for (size_t i = 0; i < mr.method_defs.size(); ++i) {
        const auto& rm = mr.method_defs[i];
        MethodDefInfo mi;
        mi.row_index = static_cast<uint32_t>(i + 1);
        mi.token = (TBL_METHODDEF << 24) | mi.row_index;
        mi.name = mr.get_string(rm.name);
        mi.rva = rm.rva;
        mi.impl_flags = rm.impl_flags;
        mi.flags = rm.flags;

        const uint8_t* bp = nullptr;
        size_t bl = 0;
        if (mr.get_blob(rm.sig, bp, bl)) {
            size_t p = 0;
            mi.sig = mr.parse_method_sig(bp, bl, p);
        }

        // Attach Param rows
        uint32_t p_start = rm.param_list;
        uint32_t p_end = (i + 1 < mr.method_defs.size())
                             ? mr.method_defs[i + 1].param_list
                             : static_cast<uint32_t>(mr.params.size() + 1);
        if (p_start >= 1 && p_end >= p_start) {
            for (uint32_t pr = p_start; pr < p_end && pr <= mr.params.size(); ++pr) {
                ParamInfo pi;
                pi.flags = mr.params[pr - 1].flags;
                pi.sequence = mr.params[pr - 1].seq;
                pi.name = mr.get_string(mr.params[pr - 1].name);
                mi.param_names.push_back(std::move(pi));
            }
        }

        // Decode CIL method body (Tiny or Fat header, ECMA-335 II.25.4)
        uint16_t code_type = mi.impl_flags & 0x0003u;
        if (rm.rva != 0 && code_type == 0) {
            size_t body_off = 0;
            if (mr.rva_to_offset(rm.rva, body_off) && body_off < size) {
                uint8_t b0 = data[body_off];
                uint8_t fmt = b0 & 0x03u;
                if (fmt == 0x02u) { // Tiny header
                    uint32_t code_sz = b0 >> 2u;
                    if (body_off + 1 + code_sz <= size) {
                        mi.has_body = true;
                        mi.is_fat = false;
                        mi.max_stack = 8;
                        mi.il_bytes.assign(data + body_off + 1, data + body_off + 1 + code_sz);
                    }
                } else if (fmt == 0x03u && body_off + 12 <= size) { // Fat header
                    uint16_t fh = rd16(data + body_off);
                    uint32_t hdr_dwords = (fh >> 12u) & 0x0Fu;
                    uint32_t hdr_bytes = hdr_dwords * 4u;
                    bool more_sects = (fh & 0x0008u) != 0;
                    mi.init_locals = (fh & 0x0010u) != 0;
                    mi.max_stack = rd16(data + body_off + 2);
                    uint32_t code_sz = rd32(data + body_off + 4);
                    mi.local_var_sig_token = rd32(data + body_off + 8);
                    if (hdr_bytes >= 12 && body_off + hdr_bytes + code_sz <= size) {
                        mi.has_body = true;
                        mi.is_fat = true;
                        mi.il_bytes.assign(data + body_off + hdr_bytes,
                                           data + body_off + hdr_bytes + code_sz);
                        // Decode LocalVarSig if present
                        if ((mi.local_var_sig_token >> 24) == TBL_STANDALONESIG) {
                            uint32_t srow = mi.local_var_sig_token & 0x00FFFFFFu;
                            if (srow >= 1 && srow <= mr.standalone_sigs.size()) {
                                const uint8_t* lbp = nullptr;
                                size_t lbl = 0;
                                if (mr.get_blob(mr.standalone_sigs[srow - 1].sig_blob, lbp, lbl) &&
                                    lbl >= 2 && lbp[0] == 0x07u) {
                                    size_t lp = 1;
                                    uint32_t count = 0;
                                    read_compressed_uint(lbp, lbl, lp, count);
                                    for (uint32_t li = 0; li < count && li < 256; ++li) {
                                        mi.locals.push_back(mr.parse_type_sig(lbp, lbl, lp, 0));
                                    }
                                }
                            }
                        }
                        // Parse EH clauses if MoreSects set
                        if (more_sects) {
                            size_t sp = body_off + hdr_bytes + code_sz;
                            sp = (sp + 3u) & ~size_t(3u);
                            while (sp + 4 <= size) {
                                uint8_t kind = data[sp];
                                bool is_fat_sect = (kind & 0x40u) != 0;
                                bool has_more = (kind & 0x80u) != 0;
                                uint32_t sect_sz = is_fat_sect
                                                       ? (rd32(data + sp) >> 8u)
                                                       : data[sp + 1];
                                if ((kind & 0x3Fu) == 0x01u && sect_sz >= 4 && sp + sect_sz <= size) {
                                    size_t cp = sp + 4;
                                    if (is_fat_sect) {
                                        while (cp + 24 <= sp + sect_sz) {
                                            EhClause eh{};
                                            eh.flags = rd32(data + cp);
                                            eh.try_offset = rd32(data + cp + 4);
                                            eh.try_length = rd32(data + cp + 8);
                                            eh.handler_offset = rd32(data + cp + 12);
                                            eh.handler_length = rd32(data + cp + 16);
                                            eh.class_token_or_filter = rd32(data + cp + 20);
                                            mi.eh_clauses.push_back(eh);
                                            cp += 24;
                                        }
                                    } else {
                                        while (cp + 12 <= sp + sect_sz) {
                                            EhClause eh{};
                                            eh.flags = rd16(data + cp);
                                            eh.try_offset = rd16(data + cp + 2);
                                            eh.try_length = data[cp + 4];
                                            eh.handler_offset = rd16(data + cp + 5);
                                            eh.handler_length = data[cp + 7];
                                            eh.class_token_or_filter = rd32(data + cp + 8);
                                            mi.eh_clauses.push_back(eh);
                                            cp += 12;
                                        }
                                    }
                                }
                                if (!has_more || sect_sz == 0) break;
                                sp += sect_sz;
                                sp = (sp + 3u) & ~size_t(3u);
                            }
                        }
                    }
                }
            }
        }
        a.methods.push_back(std::move(mi));
    }

    a.type_defs.reserve(mr.type_defs.size());
    for (size_t i = 0; i < mr.type_defs.size(); ++i) {
        const auto& rtd = mr.type_defs[i];
        TypeDefInfo td;
        td.row_index = static_cast<uint32_t>(i + 1);
        td.token = (TBL_TYPEDEF << 24) | td.row_index;
        td.flags = rtd.flags;
        td.ns = mr.get_string(rtd.ns);
        td.name = mr.get_string(rtd.name);
        td.base_type = mr.decode_typedef_or_ref(rtd.extends_ci);
        std::string full = td.full_name();

        uint32_t f_start = rtd.field_list;
        uint32_t f_end = (i + 1 < mr.type_defs.size())
                             ? mr.type_defs[i + 1].field_list
                             : static_cast<uint32_t>(a.fields.size() + 1);
        for (uint32_t fr = f_start; fr >= 1 && fr < f_end && fr <= a.fields.size(); ++fr) {
            a.fields[fr - 1].owner_type_row = td.row_index;
            a.fields[fr - 1].owner_full_name = full;
            td.field_indices.push_back(fr - 1);
        }

        uint32_t m_start = rtd.method_list;
        uint32_t m_end = (i + 1 < mr.type_defs.size())
                             ? mr.type_defs[i + 1].method_list
                             : static_cast<uint32_t>(a.methods.size() + 1);
        for (uint32_t mrow = m_start; mrow >= 1 && mrow < m_end && mrow <= a.methods.size(); ++mrow) {
            a.methods[mrow - 1].owner_type_row = td.row_index;
            a.methods[mrow - 1].owner_full_name = full;
            td.method_indices.push_back(mrow - 1);
        }

        a.type_defs.push_back(std::move(td));
    }

    a.member_refs.reserve(mr.member_refs.size());
    for (size_t i = 0; i < mr.member_refs.size(); ++i) {
        const auto& rmr = mr.member_refs[i];
        MemberRefInfo mri;
        mri.row_index = static_cast<uint32_t>(i + 1);
        mri.token = (TBL_MEMBERREF << 24) | mri.row_index;
        mri.owner_type = mr.decode_memberref_parent(rmr.class_ci);
        mri.name = mr.get_string(rmr.name);
        const uint8_t* bp = nullptr;
        size_t bl = 0;
        if (mr.get_blob(rmr.sig, bp, bl) && bl >= 1) {
            if (bp[0] == 0x06u) {
                mri.is_field = true;
                size_t p = 1;
                mri.field_type = mr.parse_type_sig(bp, bl, p, 0);
            } else {
                size_t p = 0;
                mri.method_sig = mr.parse_method_sig(bp, bl, p);
            }
        }
        a.member_refs.push_back(std::move(mri));
    }

    a.custom_attributes.reserve(mr.custom_attrs.size());
    for (const auto& rca : mr.custom_attrs) {
        CustomAttrInfo ca;
        ca.parent_token = mr.decode_has_custom_attr(rca.parent_ci);
        ca.ctor_token = mr.decode_custom_attr_type(rca.type_ci);
        if (auto* mref = a.find_member_ref_by_token(ca.ctor_token)) {
            ca.attr_type = mref->owner_type;
            ca.ctor_sig = mref->method_sig;
        } else if (auto* mdef = a.find_method_by_token(ca.ctor_token)) {
            ca.attr_type = mdef->owner_full_name;
            ca.ctor_sig = mdef->sig;
        }
        const uint8_t* bp = nullptr;
        size_t bl = 0;
        if (mr.get_blob(rca.value_blob, bp, bl)) {
            ca.raw_blob.assign(bp, bp + bl);
            decode_custom_attribute_blob(ca);
        }
        a.custom_attributes.push_back(std::move(ca));
    }

    extract_melon_and_harmony(a);
    res.ok = true;
    return res;
}

ParseResult parse_clr_assembly_file(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        ParseResult r;
        r.error = "Unable to open file: " + path;
        return r;
    }
    auto sz = ifs.tellg();
    if (sz <= 0 || sz > 256 * 1024 * 1024) {
        ParseResult r;
        r.error = "Invalid or oversized file: " + path;
        return r;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        ParseResult r;
        r.error = "Failed reading file: " + path;
        return r;
    }
    return parse_clr_assembly(buf.data(), buf.size(), path);
}

} // namespace dartloader
