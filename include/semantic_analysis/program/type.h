/** @file Language type descriptions independent of target representations. */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Language type forms, independent of target representations. */
enum class TypeKind {
  Void,
  Bool,
  Integer,
  Float,
  Nominal,
  Reference,
  Pointer,
  Array,
  Function
};

/** An immutable-by-publication type description with ID-only edges. */
struct TypeRecord {
  TypeKind kind = TypeKind::Void;
  std::string name;
  DeclarationId declaration;
  TypeId element;
  std::vector<uint64_t> dimensions;
  std::vector<TypeId> parameters;
  TypeId result;
  std::vector<DeclarationId> members;
  bool isMutable = false;
  bool canThrow = false;
  bool requiresUnsafe = false;
  bool packed = false;
  std::optional<uint64_t> alignment;
  /** Compare language descriptions when interning complete types. */
  bool operator==(const TypeRecord&) const = default;
};

}  // namespace sun::semantic_analysis::program
