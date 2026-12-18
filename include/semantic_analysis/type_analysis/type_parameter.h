/** @file Semantic type construction for source generic parameters. */
#pragma once
#include "ast/ast_common.h"
#include "semantic_analysis/declaration_registry.h"
#include "types/types.h"

/** Resolves declarations and checks Sun programs. */
namespace sun::semantic_analysis {
/** Construct the semantic type used while checking an unspecialized parameter.
 * For example, T: _Numeric retains its constraint while its body is checked.
 * @param parameter Written parameter name and optional constraint.
 * @param table Declaration table owning the selected parameter binder.
 * @param id Identity assigned to the parameter in this analysis session.
 * @return The parameter's semantic type with the owning session attached.
 */
inline sun::types::TypePtr makeTypeParameter(
    const ast::TypeParameter& parameter, const DeclarationRegistry& table,
    DeclarationId id) {
  table.getDeclarationRecord(id);
  return sun::types::Types::TypeParameter(
      parameter.name, parameter.constraint.value_or(ast::TypeConstraint{}), id,
      table.getSessionIdentity());
}
}  // namespace sun::semantic_analysis
