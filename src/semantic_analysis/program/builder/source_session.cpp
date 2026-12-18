/** @file Binds checked source facts and controls concrete output construction.
 */
#include "semantic_analysis/program/builder/semantic_program_builder.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"

/** Owns semantic construction without invoking checking or inference. */
namespace sun::semantic_analysis::program {
SemanticProgramBuilder::SemanticProgramBuilder(SemanticContext& context)
    : context_(&context), registry_(&context.declarationRegistry()) {}

SemanticContext& SemanticProgramBuilder::sourceContext() const {
  if (!context_) {
    support::logAndThrowError(
        "Source construction requires checked analysis facts");
  }
  return *context_;
}

bool SemanticProgramBuilder::setConstructionEnabled(bool enabled) {
  const auto previous = construction_.enabled;
  construction_.enabled = enabled;
  return previous;
}

bool SemanticProgramBuilder::constructionEnabled() const {
  return construction_.enabled;
}

void SemanticProgramBuilder::addImportedRoot(DeclarationId id) {
  construction_.importedRoots.insert(id);
}
}  // namespace sun::semantic_analysis::program
