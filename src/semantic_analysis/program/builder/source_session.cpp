/** @file Binds checked source facts and controls concrete output construction.
 */
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"

/** Owns semantic construction without invoking checking or inference. */
namespace sun::semantic_analysis::program {
SemanticUnitBuilder::SemanticUnitBuilder(SemanticContext& context)
    : context_(&context), registry_(&context.declarationRegistry()) {}

SemanticContext& SemanticUnitBuilder::sourceContext() const {
  if (!context_) {
    support::logAndThrowError(
        "Source construction requires checked analysis facts");
  }
  return *context_;
}

bool SemanticUnitBuilder::setConstructionEnabled(bool enabled) {
  const auto previous = construction_.enabled;
  construction_.enabled = enabled;
  return previous;
}

bool SemanticUnitBuilder::constructionEnabled() const {
  return construction_.enabled;
}

void SemanticUnitBuilder::addImportedRoot(DeclarationId id) {
  construction_.importedRoots.insert(id);
}
}  // namespace sun::semantic_analysis::program
