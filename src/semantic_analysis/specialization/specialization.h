/** @file Semantic declaration metadata and records. */
#pragma once

#include <optional>
#include <vector>

#include "semantic_analysis/program/ids.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Generic instance identity retains the unresolved versus empty pack
 * distinction. */
struct Specialization {
  /** Generic declaration from which this instance was created. */
  DeclarationId origin;
  /** Enclosing instance for a nested specialization, or an absent ID. */
  DeclarationId enclosing;
  /** Concrete type arguments in template parameter order. */
  std::vector<program::TypeId> arguments;
  /** Pack arguments; absent and resolved-empty packs have distinct identities.
   */
  std::optional<std::vector<program::TypeId>> variadic;
  /** Compare all specialization inputs, including absent versus empty packs. */
  bool operator==(const Specialization&) const = default;
};

}  // namespace sun::semantic_analysis
