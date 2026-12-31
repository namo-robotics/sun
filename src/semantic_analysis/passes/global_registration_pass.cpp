#include "semantic_analysis/passes/global_registration_pass.h"

#include "ast/block_expr_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/declaration_names.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/globals.h"

/** Provides the ordered passes for semantic analysis. */
namespace sun::semantic_analysis::passes {

void GlobalRegistrationPass::run(const sun::ast::BlockExprAST& block) const {
  forEachGlobalDeclaration(
      block, [&](const sun::ast::VariableCreationAST& global) {
        // A library's globals and C globals have no initializer to analyze
        if (global.isPrecompiled() || global.isCExtern() ||
            !declarationNames_.hasName(global) ||
            !declarations_.getDeclarationId(global)) {
          return;
        }
        declarations_.registerGlobal(declarationNames_.name(global),
                                     declarations_.getDeclarationId(global));
      });
}

}  // namespace sun::semantic_analysis::passes
