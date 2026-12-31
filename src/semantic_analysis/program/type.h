/** @file Language type descriptions independent of target representations. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "semantic_analysis/persistent_id.h"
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
  Function,
  Lambda,
  Char,
  StaticPointer,
  NullPointer,
  Slice,
  Module,
  TypeParameter
};

/** An immutable-by-publication type description with ID-only edges. */
struct TypeRecord {
  TypeKind kind = TypeKind::Void;
  std::string name;
  /** Assigned by the registry from the type description; ignored on input. */
  std::optional<semantic_analysis::PersistentTypeId> persistentId;
  /** Numeric precision; zero for nonnumeric types. */
  unsigned bitWidth = 0;
  bool isSigned = false;
  /** Distinguishes a frame-bound lambda from an environment-free lambda. */
  bool hasRefEnvironment = false;
  DeclarationId declaration;
  TypeId element;
  /** Empty dimensions denote an unsized array, never an unresolved extent. */
  std::vector<uint64_t> dimensions;
  /** Method receiver type, absent for free functions and lambdas. */
  TypeId receiver;
  /** Explicit parameter types, including expanded variadic arguments. */
  std::vector<TypeId> parameters;
  TypeId result;
  std::vector<DeclarationId> members;
  /** Direct parent of an interface; class conformance belongs to its
   * declaration. */
  std::vector<TypeId> interfaces;
  bool isMutable = false;
  bool canThrow = false;
  bool requiresUnsafe = false;
  /** A foreign signature accepts promoted arguments after its fixed parameters.
   */
  bool isCVariadic = false;
  bool packed = false;
  std::optional<uint64_t> alignment;

  /** Count ordered call operands, including a method receiver when present. */
  size_t getCallOperandCount() const {
    return parameters.size() + (receiver ? 1 : 0);
  }

  /** Read an operand type in evaluation order: receiver, then explicit
   * arguments.
   * @param index Position in a resolved call's ordered operands.
   * @return The receiver or explicit parameter type; throws for an invalid
   * index.
   */
  TypeId getCallOperandType(size_t index) const {
    if (receiver) {
      if (index == 0) {
        return receiver;
      }
      --index;
    }
    return parameters.at(index);
  }

  /** Compare language descriptions when interning complete types. */
  bool operator==(const TypeRecord& other) const {
    return std::tie(kind, bitWidth, isSigned, hasRefEnvironment, declaration,
                    element, dimensions, receiver, parameters, result, members,
                    interfaces, isMutable, canThrow, requiresUnsafe,
                    isCVariadic, packed, alignment) ==
           std::tie(other.kind, other.bitWidth, other.isSigned,
                    other.hasRefEnvironment, other.declaration, other.element,
                    other.dimensions, other.receiver, other.parameters,
                    other.result, other.members, other.interfaces,
                    other.isMutable, other.canThrow, other.requiresUnsafe,
                    other.isCVariadic, other.packed, other.alignment);
  }
};

}  // namespace sun::semantic_analysis::program
