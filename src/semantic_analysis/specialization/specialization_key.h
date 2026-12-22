/** @file Semantic arguments identifying a template specialization. */
#pragma once
#include "semantic_analysis/declaration_registry.h"
#include "types/types.h"

/** Identifies generic instances by their semantic arguments. */
namespace sun::semantic_analysis {
/** The semantic inputs that distinguish instances of one template. */
struct SpecializationKey {
  DeclarationId source;
  DeclarationId enclosing;
  std::vector<sun::types::TypePtr> arguments;
  std::optional<std::vector<sun::types::TypePtr>> variadic;

  /** Convert frontend arguments to identity recipes without borrowing types.
   * For example, a recursive class argument becomes its reserved declaration
   * ID.
   * @param registry Session registry resolving nominal identities.
   * @return Canonical identity inputs for registration.
   */
  SpecializationIdentity getIdentity(const DeclarationRegistry& registry) const;

  /** Compare semantic types, including nominal declaration identities. */
  bool operator==(const SpecializationKey& other) const;
};

/** Bucket instances by template and argument kinds; equality checks structure.
 */
struct SpecializationKeyHash {
  /** Computes a hash for the supplied value for use in unordered containers. */
  size_t operator()(const SpecializationKey& key) const {
    size_t hash = key.source.index();
    auto combine = [&](size_t value) { hash = hash * 31 + value; };
    combine(key.enclosing.index());
    combine(key.arguments.size());
    for (const auto& arg : key.arguments) {
      combine(arg ? static_cast<size_t>(arg->getKind()) + 1 : 0);
    }
    combine(key.variadic.has_value());
    if (key.variadic) {
      combine(key.variadic->size());
      for (const auto& arg : *key.variadic) {
        combine(arg ? static_cast<size_t>(arg->getKind()) + 1 : 0);
      }
    }
    return hash;
  }
};

}  // namespace sun::semantic_analysis
