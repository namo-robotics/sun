/** Resolves the source declaration of a session-owned nominal type. */
#include "types/nominal_type.h"

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/type_registry.h"  // IWYU pragma: keep

/** Implements shared type descriptions and queries. */
namespace sun::types {
sun::semantic_analysis::DeclarationId NominalType::sourceDeclaration(
    const DeclarationRegistry& table) const {
  if (!belongsTo(table)) {
    logAndThrowError("Nominal type belongs to another analysis session");
  }
  const auto& record = table.getDeclarationRecord(getDeclarationId());
  return table.getSourceDeclaration(getDeclarationId()).specialization
             ? table.getSourceDeclaration(getDeclarationId())
                   .specialization->source
             : getDeclarationId();
}

}  // namespace sun::types
