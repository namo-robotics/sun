#include "semantic_analysis/passes/declaration_naming_pass.h"

#include <string>
#include <vector>

#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/qualified_name.h"

using sun::ast::ASTNodeType;
using sun::ast::ExprAST;

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {
/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Fill a declaration's name while retaining imported or generated identities.
 */
template <typename Declaration>
const QualifiedName& nameDeclaration(
    ExpressionFacts& expressionFacts, Declaration& declaration,
    const std::vector<std::string>& scopePath) {
  if (!expressionFacts.hasName(declaration)) {
    expressionFacts.setName(declaration,
                            QualifiedName(scopePath, declaration.getName()));
  }
  return expressionFacts.name(declaration);
}

/** Share name assignment while each pass supplies its own scope boundary. */
void assignNames(ExpressionFacts& expressionFacts, ExprAST& root,
                 const std::vector<std::string>& scopePath, bool moduleLevel,
                 bool skipImportedMoons) {
  const auto visitChildren = [&](const std::vector<std::string>& childScope,
                                 bool childModuleLevel) {
    sun::ast::forEachChild(root, [&](const ExprAST& child) {
      assignNames(expressionFacts, const_cast<ExprAST&>(child), childScope,
                  childModuleLevel, skipImportedMoons);
    });
  };
  const QualifiedName* namedScope = nullptr;
  switch (root.getType()) {
    case ASTNodeType::MODULE:
      namedScope = &nameDeclaration(
          expressionFacts, static_cast<sun::ast::ModuleAST&>(root), scopePath);
      moduleLevel = true;
      break;
    case ASTNodeType::MOON_SCOPE: {
      const auto& moon = static_cast<sun::ast::MoonScopeAST&>(root);
      if (skipImportedMoons && !moon.isOwnBundle()) {
        return;
      }
      auto childScope = scopePath;
      if (!moon.getContentHash().empty()) {
        childScope.push_back(moon.getContentHash());
      }
      visitChildren(childScope, moduleLevel);
      return;
    }
    case ASTNodeType::CLASS_DEFINITION:
      namedScope = &nameDeclaration(
          expressionFacts, static_cast<sun::ast::ClassDefinitionAST&>(root),
          scopePath);
      moduleLevel = false;
      break;
    case ASTNodeType::INTERFACE_DEFINITION:
      namedScope = &nameDeclaration(
          expressionFacts, static_cast<sun::ast::InterfaceDefinitionAST&>(root),
          scopePath);
      moduleLevel = false;
      break;
    case ASTNodeType::ENUM_DEFINITION:
      nameDeclaration(expressionFacts,
                      static_cast<sun::ast::EnumDefinitionAST&>(root),
                      scopePath);
      return;
    case ASTNodeType::FUNCTION:
      nameDeclaration(expressionFacts,
                      static_cast<sun::ast::FunctionAST&>(root).getProtoMut(),
                      scopePath);
      return;
    case ASTNodeType::LAMBDA:
      return;
    case ASTNodeType::VARIABLE_CREATION:
      if (moduleLevel) {
        nameDeclaration(expressionFacts,
                        static_cast<sun::ast::VariableCreationAST&>(root),
                        scopePath);
      }
      break;
    case ASTNodeType::REFERENCE_CREATION:
      if (moduleLevel) {
        nameDeclaration(expressionFacts,
                        static_cast<sun::ast::ReferenceCreationAST&>(root),
                        scopePath);
      }
      break;
    default:
      break;
  }
  if (namedScope) {
    auto childScope = namedScope->scopePath;
    childScope.push_back(namedScope->baseName);
    visitChildren(childScope, moduleLevel);
  } else {
    visitChildren(scopePath, moduleLevel);
  }
}

}  // namespace

void DeclarationNamingPass::run(ExprAST& root,
                                const std::vector<std::string>& scopePath,
                                bool moduleLevel,
                                bool skipImportedMoons) const {
  assignNames(expressionFacts_, root, scopePath, moduleLevel,
              skipImportedMoons);
}

/** Assigns a qualified name to a declaration within its lexical scope. */
void assignLocalDeclarationName(ExpressionFacts& expressionFacts,
                                ExprAST& declaration,
                                const std::vector<std::string>& scopePath) {
  const auto nameType = [&](auto& type) {
    const auto& name = nameDeclaration(expressionFacts, type, scopePath);
    auto methodScope = name.scopePath;
    methodScope.push_back(name.baseName);
    for (const auto& method : type.getMethods()) {
      nameDeclaration(expressionFacts, method.function->getProtoMut(),
                      methodScope);
    }
  };
  switch (declaration.getType()) {
    case ASTNodeType::CLASS_DEFINITION:
      nameType(static_cast<sun::ast::ClassDefinitionAST&>(declaration));
      break;
    case ASTNodeType::INTERFACE_DEFINITION:
      nameType(static_cast<sun::ast::InterfaceDefinitionAST&>(declaration));
      break;
    case ASTNodeType::ENUM_DEFINITION:
      nameDeclaration(expressionFacts,
                      static_cast<sun::ast::EnumDefinitionAST&>(declaration),
                      scopePath);
      break;
    case ASTNodeType::FUNCTION:
      nameDeclaration(
          expressionFacts,
          static_cast<sun::ast::FunctionAST&>(declaration).getProtoMut(),
          scopePath);
      break;
    default:
      break;
  }
}

void DeclarationNamingPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports,
    const std::vector<std::string>& scopePath) const {
  for (auto* moon : imports) {
    run(*moon, scopePath, true);
  }
}

}  // namespace sun::semantic_analysis::passes
