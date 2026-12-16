#pragma once

#include <cstdint>
#include "dartloader/types.hpp"

namespace dartloader {

// Slot indices in DartRuntimeVtable. Every slot is one pointer wide:
//   ARM64: byte offset = static_cast<uint32_t>(slot) * 8
//   ARM32: byte offset = static_cast<uint32_t>(slot) * 4
// Every helper function takes at most 4 integer/pointer arguments (no float or
// 64-bit by-value arguments) so the ABI is identical across AAPCS64 and AAPCS32
// (both softfp and hardfp) with zero stack arguments.
// 64-bit return values travel in x0 (ARM64) or r0:r1 (ARM32).
enum class VtableSlot : uint32_t {
    GetUserString = 0, // uint64_t (DartVmContext* ctx, uint32_t str_idx)
    InvokeMethod  = 1, // uint64_t (DartVmContext* ctx, uint32_t call_site_idx, uint64_t* args, uint32_t argc)
    LoadField     = 2, // uint64_t (DartVmContext* ctx, uint32_t field_site_idx, uint64_t* obj_slot)
    StoreField    = 3, // void     (DartVmContext* ctx, uint32_t field_site_idx, uint64_t* obj_and_val)
    LoadFieldAddr = 4, // uint64_t (DartVmContext* ctx, uint32_t field_site_idx, uint64_t* obj_slot)
    LoadStatic    = 5, // uint64_t (DartVmContext* ctx, uint32_t field_site_idx)
    StoreStatic   = 6, // void     (DartVmContext* ctx, uint32_t field_site_idx, uint64_t* val_slot)
    LoadStaticAddr= 7, // uint64_t (DartVmContext* ctx, uint32_t field_site_idx)
    NewArray      = 8, // uint64_t (DartVmContext* ctx, uint32_t type_site_idx, uint32_t length)
    LoadLength    = 9, // uint64_t (DartVmContext* ctx, uint64_t* arr_slot)
    LoadElem      = 10,// uint64_t (DartVmContext* ctx, uint32_t elem_kind, uint64_t* arr_and_idx)
    StoreElem     = 11,// void     (DartVmContext* ctx, uint32_t elem_kind, uint64_t* arr_idx_val)
    LoadElemAddr  = 12,// uint64_t (DartVmContext* ctx, uint32_t type_site_idx, uint64_t* arr_and_idx)
    TypeOp        = 13,// uint64_t (DartVmContext* ctx, uint32_t op_kind, uint32_t type_site_idx, uint64_t* val_slot)
    ThrowEx       = 14,// void     (DartVmContext* ctx, uint32_t flags, uint64_t* ex_slot)
    MathOp        = 15,// uint64_t (DartVmContext* ctx, uint32_t math_op_kind, uint64_t* args)
    Unimplemented = 16,// void     (DartVmContext* ctx, uint32_t method_idx, uint32_t il_offset, uint32_t opcode)
    Count         = 17
};

enum class CtxSlot : uint32_t {
    Vtable        = 0,
    ModInstance   = 1,
    Runtime       = 2,
    ConstPool     = 3,
    StaticFields  = 4,
    LastException = 5,
    ModuleBase    = 6,
    Reserved      = 7,
    Count         = 8
};

enum class ElemKind : uint32_t {
    I1  = 0, U1 = 1, I2 = 2, U2 = 3, I4 = 4, U4 = 5, I8 = 6,
    R4  = 7, R8 = 8, I  = 9, Ref = 10, Any = 11
};

enum class TypeOpKind : uint32_t {
    Box       = 0,
    Unbox     = 1,
    UnboxAny  = 2,
    CastClass = 3,
    IsInst    = 4,
    InitObj   = 5,
    SizeOf    = 6,
    LdToken   = 7,
    LdFtn     = 8,
    LdVirtFtn = 9,
    LdObj     = 10,
    StObj     = 11,
};

enum class MathOpKind : uint32_t {
    F32Rem    = 0,
    F64Rem    = 1,
    I32SDiv   = 2,
    I32UDiv   = 3,
    I32SRem   = 4,
    I32URem   = 5,
    I64SDiv   = 6,
    I64UDiv   = 7,
    I64SRem   = 8,
    I64URem   = 9,
    I64Shl    = 10,
    I64Shr    = 11,
    I64ShrUn  = 12,
    I64ToF32  = 13,
    U64ToF32  = 14,
    I64ToF64  = 15,
    U64ToF64  = 16,
    F32ToI64  = 17,
    F32ToU64  = 18,
    F64ToI64  = 19,
    F64ToU64  = 20,
    I32AddOvf = 21,
    I32SubOvf = 22,
    I32MulOvf = 23,
    I64AddOvf = 24,
    I64SubOvf = 25,
    I64MulOvf = 26,
};

enum class CallKind : uint8_t {
    Call = 0,
    CallVirt = 1,
    NewObj = 2,
};

inline constexpr uint32_t vtable_offset(Arch arch, VtableSlot slot) {
    return static_cast<uint32_t>(slot) * (arch == Arch::Arm64 ? 8u : 4u);
}

inline constexpr uint32_t ctx_offset(Arch arch, CtxSlot slot) {
    return static_cast<uint32_t>(slot) * (arch == Arch::Arm64 ? 8u : 4u);
}

struct DartVmContext;

struct DartRuntimeVtable {
    uint64_t (*get_user_string)(DartVmContext* ctx, uint32_t str_idx);
    uint64_t (*invoke_method)(DartVmContext* ctx, uint32_t call_site_idx, uint64_t* args, uint32_t argc);
    uint64_t (*load_field)(DartVmContext* ctx, uint32_t field_site_idx, uint64_t* obj_slot);
    void     (*store_field)(DartVmContext* ctx, uint32_t field_site_idx, uint64_t* obj_and_val);
    uint64_t (*load_field_addr)(DartVmContext* ctx, uint32_t field_site_idx, uint64_t* obj_slot);
    uint64_t (*load_static)(DartVmContext* ctx, uint32_t field_site_idx);
    void     (*store_static)(DartVmContext* ctx, uint32_t field_site_idx, uint64_t* val_slot);
    uint64_t (*load_static_addr)(DartVmContext* ctx, uint32_t field_site_idx);
    uint64_t (*new_array)(DartVmContext* ctx, uint32_t type_site_idx, uint32_t length);
    uint64_t (*load_length)(DartVmContext* ctx, uint64_t* arr_slot);
    uint64_t (*load_elem)(DartVmContext* ctx, uint32_t elem_kind, uint64_t* arr_and_idx);
    void     (*store_elem)(DartVmContext* ctx, uint32_t elem_kind, uint64_t* arr_idx_val);
    uint64_t (*load_elem_addr)(DartVmContext* ctx, uint32_t type_site_idx, uint64_t* arr_and_idx);
    uint64_t (*type_op)(DartVmContext* ctx, uint32_t op_kind, uint32_t type_site_idx, uint64_t* val_slot);
    void     (*throw_ex)(DartVmContext* ctx, uint32_t flags, uint64_t* ex_slot);
    uint64_t (*math_op)(DartVmContext* ctx, uint32_t math_op_kind, uint64_t* args);
    void     (*unimplemented)(DartVmContext* ctx, uint32_t method_idx, uint32_t il_offset, uint32_t opcode);
};

static_assert(sizeof(DartRuntimeVtable) == static_cast<size_t>(VtableSlot::Count) * sizeof(void*),
              "DartRuntimeVtable layout must remain pointer-packed");

struct DartVmContext {
    const DartRuntimeVtable* vtable;
    void* mod_instance;
    void* runtime;
    void* const_pool;
    void* static_fields;
    uint64_t* last_exception;
    uintptr_t module_base;
    uintptr_t reserved;
};

static_assert(sizeof(DartVmContext) == static_cast<size_t>(CtxSlot::Count) * sizeof(void*),
              "DartVmContext layout must remain pointer-packed");

// Canonical calling convention of every translated CIL method body.
using CanonicalMethodFn = uint64_t (*)(DartVmContext* ctx, const uint64_t* args);

// Native math helper implementation shared between MelonRuntime and tests.
uint64_t execute_math_op(MathOpKind op, const uint64_t* args);

} // namespace dartloader
