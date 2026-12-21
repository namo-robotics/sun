/** Checks function, module, and type-alias declarations. */
#include "semantic_analysis/declaration_analysis/declaration_analyzer.h"

#include <algorithm>

#include "ast/ast_common.h"
#include "ast/declare_type_ast.h"
#include "ast/function_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/prototype_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/error.h"
#include "types/type.h"
#include "types/type_factory.h"

using sun::semantic_analysis::QualifiedName;
using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::PrototypeAST;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

void DeclarationAnalyzer::analyzeFunctionDefinition(
    sun::ast::FunctionAST& func) {
  if (sema_.hasPrerequisiteBody(func)) {
    return;
  }
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  // Get function signature info (includes qualified name with function
  // context)
  FunctionInfo funcInfo = getFunctionInfo(func);

  if (funcInfo.isForwardDeclaration) {
    const sun::semantic_analysis::CallableSignature signature{
        funcInfo.qualifiedName.baseName, funcInfo.paramTypes};
    const auto definition = ctx_.scope()->functions.find(signature);
    if (definition != ctx_.scope()->functions.end() &&
        !definition->second.isForwardDeclaration) {
      if (!definition->second.returnType->equals(*funcInfo.returnType) ||
          definition->second.canThrow != funcInfo.canThrow) {
        logAndThrowError("Forward declaration does not match its definition",
                         func.getLocation());
      }
      ctx_.expressionFacts().setTarget(func, definition->second.declarationId);
    }
  }

  // Apply computed info to prototype
  applyFunctionInfoToProto(proto, funcInfo);

  // Templates were registered by the type registration pass.
  // Only register non-template functions in the normal function table.
  // Templates are looked up via the genericFunctions table instead.
  if (!ctx_.state().prototypes.isTemplate(proto)) {
    ctx_.currentScope().declareFunction(funcInfo.qualifiedName.baseName,
                                        funcInfo, ctx_.currentLocation());
  }

  // Analyze the function body
  if (ctx_.state().prototypes.isTemplate(proto)) {
    sema_.analyzeTemplateBody(func);
  } else {
    sema_.builder().beginFunctionConstruction(func);
    sema_.bodies().analyzeFunction(func);
  }

  // Set the function type on the function node
  ctx_.expressionFacts().setExpressionType(
      func, Types::Function(funcInfo.returnType, funcInfo.paramTypes,
                            funcInfo.canThrow));
  sema_.builder().finishFunctionConstruction(func);
}

void DeclarationAnalyzer::analyzeModuleDefinition(sun::ast::ModuleAST& nsDecl) {
  // Enter the namespace scope
  ctx_.enterScope(ctx_.currentScope().declareModule(
      nsDecl, ctx_.expressionFacts().name(nsDecl),
      ctx_.declarationRegistry().getDeclarationId(nsDecl)));

  // Analyze the body of the namespace
  // Functions handle their own qualified name registration in FUNCTION case
  for (const auto& bodyExpr : nsDecl.getBody().getBody()) {
    if (bodyExpr->getType() == sun::ast::ASTNodeType::VARIABLE_CREATION) {
      // Variables need special handling to register in namespacedVariables
      auto& varCreate = static_cast<sun::ast::VariableCreationAST&>(*bodyExpr);
      if (bodyExpr->isPrecompiled()) {
        // A global imported from a .moon: the storage and its initial
        // value live in the bundle, so there is nothing to analyze — only
        // the type to resolve and the name to register.
        registerImportedVariable(varCreate);
        continue;
      }
      // A tracked global registers itself, possibly before the walk gets
      // here; any other variable is registered now.
      const bool tracked = isTrackedGlobal(varCreate);
      sema_.analyzeExpr(*bodyExpr);
      if (!tracked) {
        registerModuleVariable(varCreate);
      }
    } else {
      sema_.analyzeExpr(*bodyExpr);
    }
  }

  // Exit the namespace scope
  ctx_.exitScope();
  ctx_.expressionFacts().setExpressionType(nsDecl, Types::Void());
}

void DeclarationAnalyzer::analyzeMoonScope(sun::ast::ExprAST& expr) {
  // A bundle's declarations live under its content hash, whether they are
  // an import's stubs or the sources of the bundle being built
  auto& moonScope = static_cast<sun::ast::MoonScopeAST&>(expr);
  const std::string& contentHash = moonScope.getContentHash();
  if (!contentHash.empty()) {
    ctx_.enterModuleScope(contentHash);
  }
  // An import's contents are stubs — signatures whose bodies were stripped
  // when the moon was built — so body-shape checks are off while we are in
  // there. The bundle being built is ordinary source and keeps every check.
  const bool stubs = !moonScope.isOwnBundle();
  if (stubs) {
    ctx_.enterMoonScope();
  }
  for (const auto& bodyExpr : moonScope.getBody().getBody()) {
    sema_.analyzeExpr(*bodyExpr);
  }
  if (stubs) {
    ctx_.exitMoonScope();
  }
  if (!contentHash.empty()) {
    ctx_.exitScope();
  }
  ctx_.expressionFacts().setExpressionType(expr, Types::Void());
}

void DeclarationAnalyzer::analyzeDeclareType(
    sun::ast::DeclareTypeAST& declareExpr) {
  const auto resolvedType = prepareTypeDeclaration(declareExpr);
  ctx_.expressionFacts().setExpressionType(declareExpr, Types::Void());
  sema_.builder().constructTypeDeclaration(declareExpr, resolvedType);
}

TypePtr DeclarationAnalyzer::prepareTypeDeclaration(
    sun::ast::DeclareTypeAST& declaration) {
  if (auto found = preparedTypeDeclarations_.find(&declaration);
      found != preparedTypeDeclarations_.end()) {
    return found->second;
  }
  const auto repeated =
      std::find(typeDeclarationsInProgress_.begin(),
                typeDeclarationsInProgress_.end(), &declaration);
  if (repeated != typeDeclarationsInProgress_.end()) {
    std::string cycle;
    for (auto entry = repeated; entry != typeDeclarationsInProgress_.end();
         ++entry) {
      cycle += (*entry)->getAliasName() + " -> ";
    }
    logAndThrowError(
        "Type alias depends on itself: " + cycle + declaration.getAliasName(),
        declaration.getLocation());
  }
  typeDeclarationsInProgress_.push_back(&declaration);
  auto restore =
      llvm::make_scope_exit([&] { typeDeclarationsInProgress_.pop_back(); });
  SemanticContext::SourceFileGuard sourceFile(ctx_,
                                              declaration.getSourceFileId());
  SemanticContext::LocationGuard location(ctx_, declaration.getLocation());
  const auto resolvedType = sema_.typeResolver().typeAnnotationToType(
      declaration.getTypeAnnotation());
  if (declaration.hasAlias()) {
    ctx_.currentScope().declareTypeAlias(
        declaration.getAliasName(), resolvedType, declaration.getLocation());
  }
  preparedTypeDeclarations_.emplace(&declaration, resolvedType);
  sema_.builder().constructTypeDeclaration(declaration, resolvedType);
  return resolvedType;
}

TypePtr DeclarationAnalyzer::resolveTypeAlias(const std::string& name) {
  for (auto* scope = ctx_.scope(); scope; scope = scope->parent) {
    if (auto found = scope->typeAliases.find(name);
        found != scope->typeAliases.end()) {
      return found->second;
    }
    if (auto found = scope->typeAliasDeclarations.find(name);
        found != scope->typeAliasDeclarations.end()) {
      SemanticContext::ScopeSwitchGuard definitionScope(ctx_, scope);
      resolvePendingDeclaration(*found->second);
      return prepareTypeDeclaration(*found->second);
    }
  }
  return nullptr;
}

}  // namespace sun::semantic_analysis
