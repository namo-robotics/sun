#include "semantic_analysis/passes/import_library_declarations_pass.h"

#include <string>
#include <unordered_set>
#include <vector>

#include "ast/ast_children.h"
#include "ast/exception_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/declaration_registry.h"

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {

void ImportLibraryDeclarationsPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports) const {
  std::unordered_set<std::string> catchDeclarations;
  /** Locate catch identities in retained template bodies before registration.
   * Older libraries describe these declarations as variables because their
   * parser represents catch parameters with variable syntax.
   */
  const auto collectCatchDeclarations = [&](const auto& self,
                                            const ast::ExprAST& node) -> void {
    if (const auto* statement = dynamic_cast<const ast::TryCatchAST*>(&node)) {
      for (const auto& handler : statement->handlers) {
        if (handler.binding && handler.binding->sourceDeclaration().imported) {
          catchDeclarations.insert(
              handler.binding->sourceDeclaration().imported->persistentId);
        }
      }
    }
    ast::forEachChild(node,
                      [&](const ast::ExprAST& child) { self(self, child); });
  };
  for (const auto* moon : imports) {
    collectCatchDeclarations(collectCatchDeclarations, *moon);
  }
  for (const auto* moon : imports) {
    auto records = moon->importedDeclarations;
    for (auto& record : records) {
      if (record.kind == static_cast<uint32_t>(DeclarationKind::Variable) &&
          catchDeclarations.contains(record.persistentId)) {
        record.kind = static_cast<uint32_t>(DeclarationKind::Binding);
      }
    }
    declarations_.importLibraryDeclarationRecords(records);
  }
}

}  // namespace sun::semantic_analysis::passes
