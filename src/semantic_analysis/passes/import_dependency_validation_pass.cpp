#include "semantic_analysis/passes/import_dependency_validation_pass.h"

#include <vector>

#include "ast/moon_scope_ast.h"
#include "semantic_analysis/semantic_context.h"

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {

void ImportDependencyValidationPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports) const {
  for (const auto* moon : imports) {
    for (const auto& requirement : moon->requiredDeclarations) {
      context_.requireDeclaration(requirement.persistentId, moon->getMoonPath(),
                                  requirement.expectedKind,
                                  requirement.displayName);
    }
  }
}

}  // namespace sun::semantic_analysis::passes
