/** Registers imported variable contracts and source using declarations. */
#include <string>
#include <utility>

#include "ast/using_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/constants/constant_value.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_analysis/declaration_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "types/type.h"
#include "types/type_utils.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::ast::VariableCreationAST;
using sun::types::TypePtr;

void DeclarationAnalyzer::registerImportedVariable(
    VariableCreationAST& varCreate) {
  // A bundle always states a global's type and never ships its initializer
  if (!varCreate.hasTypeAnnotation()) {
    return;
  }
  TypePtr type =
      sema_.typeResolver().typeAnnotationToType(*varCreate.getTypeAnnotation());
  if (!type) {
    return;
  }
  ctx_.expressionFacts().setExpressionType(varCreate, type);

  // A `const` the library computed at compile time can be computed with here
  // too; the storage is still the library's.
  if (varCreate.isConst() && varCreate.getImportedConstant() &&
      !ctx_.expressionFacts().globalInitializer(varCreate)) {
    if (auto value = constants::adoptType(*varCreate.getImportedConstant(),
                                          sun::types::unwrapRef(type))) {
      constants::GlobalInitRecord record;
      record.kind = constants::GlobalInitKind::Image;
      record.isConst = true;
      record.value = std::move(*value);
      ctx_.expressionFacts().setGlobalInitializer(varCreate, std::move(record));
    }
  }

  // Bare-name lookup goes through `variables`, which body analysis would
  // normally populate; there is no body to analyze here.
  const auto declarationId =
      ctx_.declarationRegistry().getDeclarationId(varCreate);
  const auto& qualifiedName = ctx_.expressionFacts().name(varCreate);
  ctx_.currentScope().declareImportedVariable(
      varCreate.getName(), VariableInfo{.type = type,
                                        .isGlobal = true,
                                        .isFunctionParam = false,
                                        .isConst = varCreate.isConst(),
                                        .qualifiedName = qualifiedName,
                                        .visibility = varCreate.getVisibility(),
                                        .isCExtern = varCreate.isCExtern(),
                                        .declarationId = declarationId});

  // Preserve the bundle-qualified symbol that owns the imported storage.
  ctx_.currentScope().declareModuleVariable(
      qualifiedName, type, varCreate.getVisibility(), varCreate.isConst(),
      varCreate.isCExtern(), declarationId);
  sema_.builder().constructVariable(varCreate, type);
}

void DeclarationAnalyzer::registerUsing(sun::ast::UsingAST& usingDecl) {
  // "using A.B;" where A.B is a module name means "import all from A.B"
  std::string namespacePath = usingDecl.getNamespacePathString();
  std::string target = usingDecl.getTarget();
  if (usingDecl.getModuleDeclaration()) {
    auto id = ctx_.state().declarationRegistry.findDeclarationByPersistentId(
        *usingDecl.getModuleDeclaration());
    // A retained using may serve only a body already compiled into the bundle.
    // Actual nominal and module references still require their exact
    // dependency.
    if (!id) {
      return;
    }
    auto* scope = ctx_.lookupModuleScope(id);
    namespacePath =
        static_cast<const ModuleScope&>(*scope).qualifiedName.lookupName();
    if (usingDecl.isModuleImport()) {
      target = "*";
    }
  }

  if (!usingDecl.getModuleDeclaration() && !usingDecl.isModuleImport()) {
    std::string displayPath =
        namespacePath.empty() ? target : namespacePath + "." + target;
    if (auto* modScope = ctx_.lookupModuleScope(displayPath)) {
      ctx_.requireModuleAccessible(*modScope, usingDecl.getLocation());
      UsingImport import(displayPath, "*");
      ctx_.addUsingImport(import);
      ctx_.addImportBinding(ImportBinding::wildcard(modScope));
      return;
    }
  }

  // Normal case: import symbol or wildcard from namespace
  UsingImport import(namespacePath, target);
  ctx_.addUsingImport(import);
  if (auto* modScope = ctx_.lookupModuleScope(namespacePath)) {
    ctx_.requireModuleAccessible(*modScope, usingDecl.getLocation());
    if (import.isWildcard) {
      ctx_.addImportBinding(ImportBinding::wildcard(modScope));
    } else {
      ctx_.addImportBinding(ImportBinding(target, modScope, target));
    }
  }
}

}  // namespace sun::semantic_analysis
