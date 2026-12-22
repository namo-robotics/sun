/** @file Structural type inputs for persistent specialization identities. */
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/persistent_id.h"

/** Shares declaration identity inputs between registration and publication. */
namespace sun::semantic_analysis {

/** A type identity recipe whose nominal declarations may resolve later.
 * For example, an array of a recursive class refers to the class ID without
 * expanding its fields. Children contain the element, or the callable result
 * followed by its parameters.
 */
struct IdentityType {
  /** Structural identity forms accepted by specialization registration. */
  enum class Kind {
    Unresolved,
    Exact,
    Nominal,
    Reference,
    Pointer,
    StaticPointer,
    Array,
    Function
  };
  Kind kind = Kind::Unresolved;
  std::optional<PersistentTypeId> exact;
  DeclarationId declaration;
  std::vector<IdentityType> children;
  std::vector<uint64_t> dimensions;
  bool isMutable = false;
  bool canThrow = false;
  bool isLambda = false;
  bool hasRefEnvironment = false;
  bool requiresUnsafe = false;
  bool isCVariadic = false;

  /** Compare recipes without requiring their declarations to be resolved. */
  bool operator==(const IdentityType&) const = default;
};

/** Canonical arguments identifying an instance without retaining frontend
 * types. For example, Box<i32> retains Box's ID and an identity recipe for i32.
 */
struct SpecializationIdentity {
  DeclarationId source;
  DeclarationId enclosing;
  std::vector<IdentityType> arguments;
  std::optional<std::vector<IdentityType>> variadic;
  /** Compare identity inputs without requiring their dependencies to resolve.
   */
  bool operator==(const SpecializationIdentity&) const = default;
};

}  // namespace sun::semantic_analysis
