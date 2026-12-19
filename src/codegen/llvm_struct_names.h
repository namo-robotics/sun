/** Defines stable names for builtin LLVM storage representations. */
#pragma once

#include <cstddef>

/** Describes builtin machine representations used by the backend. */
namespace sun::codegen::builtin {

/**
 * Layout patterns for well-known struct types
 */
enum class Layout {
  PtrPtr,     // { ptr, ptr }       - closure, interface_fat
  PtrI64,     // { ptr, i64 }       - static_ptr_struct
  PtrI32Ptr,  // { ptr, i32, ptr }  - array_struct
};

/**
 * Info about a well-known struct type
 */
struct StructInfo {
  const char* name;
  Layout layout;
};

// All well-known struct types - iterate over this array
constexpr StructInfo All[] = {
    {"closure", Layout::PtrPtr},            // { ptr func, ptr env }
    {"static_ptr_struct", Layout::PtrI64},  // { ptr data, i64 length }
    {"interface_fat", Layout::PtrPtr},      // { ptr data, ptr vtable }
    {"array_struct", Layout::PtrI32Ptr},    // { ptr data, i32 ndims, ptr dims }
};

constexpr size_t Count = sizeof(All) / sizeof(All[0]);

// Names retained in generated bitcode, including existing Moon bundles.
constexpr const char* Closure = "closure";
constexpr const char* StaticPtr = "static_ptr_struct";
constexpr const char* InterfaceFat = "interface_fat";
constexpr const char* ArrayStruct = "array_struct";

}  // namespace sun::codegen::builtin
