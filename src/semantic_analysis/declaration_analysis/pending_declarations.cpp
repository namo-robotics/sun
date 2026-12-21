/** @file Resolves contracts waiting for compile-time values after collection.
 */
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/declaration_analysis/declaration_analyzer.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/interface_type.h"

/** Prepares declarations without entering bodies during initial collection. */
namespace sun::semantic_analysis {

void DeclarationAnalyzer::collectConstantDependencies(
    const ast::TypeAnnotation& annotation,
    std::set<const ast::ExprAST*>& visitedDeclarations,
    std::vector<ConstantDependency>& dependencies) {
  for (const auto& dimension : annotation.arrayDimensions) {
    if (!dimension.size) {
      dependencies.push_back(
          {&dimension, ctx_.scope(), ctx_.currentSourceFileId()});
    }
  }
  if (annotation.elementType) {
    collectConstantDependencies(*annotation.elementType, visitedDeclarations,
                                dependencies);
  }
  if (annotation.returnType) {
    collectConstantDependencies(*annotation.returnType, visitedDeclarations,
                                dependencies);
  }
  for (const auto& parameter : annotation.paramTypes) {
    collectConstantDependencies(*parameter, visitedDeclarations, dependencies);
  }
  for (const auto& argument : annotation.typeArguments) {
    collectConstantDependencies(*argument, visitedDeclarations, dependencies);
  }
  for (auto* scope = ctx_.scope(); scope; scope = scope->parent) {
    if (scope->typeAliases.contains(annotation.baseName)) {
      return;
    }
    if (auto found = scope->typeAliasDeclarations.find(annotation.baseName);
        found != scope->typeAliasDeclarations.end()) {
      collectConstantDependenciesInDefinitionScope(
          *found->second, scope, visitedDeclarations, dependencies);
      return;
    }
  }
  if (const auto classType = ctx_.lookupClass(annotation.baseName)) {
    const auto found =
        ctx_.classDefinitions.find(classType->getDeclarationId());
    if (found != ctx_.classDefinitions.end()) {
      collectConstantDependenciesInDefinitionScope(
          *found->second.node, found->second.scope, visitedDeclarations,
          dependencies);
    }
  }
  if (const auto interfaceType = ctx_.lookupInterface(annotation.baseName)) {
    const auto found =
        ctx_.interfaceDefinitions.find(interfaceType->getDeclarationId());
    if (found != ctx_.interfaceDefinitions.end()) {
      collectConstantDependenciesInDefinitionScope(
          *found->second.node, found->second.scope, visitedDeclarations,
          dependencies);
    }
  } else if (const auto* generic =
                 ctx_.lookupGenericInterface(annotation.baseName)) {
    const auto definitionScope = generic->definitionScope.lock();
    collectConstantDependenciesInDefinitionScope(
        *generic->AST, definitionScope.get(), visitedDeclarations,
        dependencies);
  }
  if (!annotation.typeArguments.empty()) {
    if (const auto* generic = ctx_.lookupGenericEnum(annotation.baseName)) {
      const auto definitionScope = generic->definitionScope.lock();
      SemanticContext::ScopeSwitchGuard scope(ctx_, definitionScope.get());
      SemanticContext::SourceFileGuard file(ctx_,
                                            generic->AST->getSourceFileId());
      if (visitedDeclarations.insert(generic->AST).second) {
        collectConstantDependencies(*generic->AST, visitedDeclarations,
                                    dependencies);
      }
    }
    if (const auto* generic = ctx_.lookupGenericClass(annotation.baseName)) {
      const auto definitionScope = generic->definitionScope.lock();
      collectConstantDependenciesInDefinitionScope(
          *generic->AST, definitionScope.get(), visitedDeclarations,
          dependencies);
    }
  }
}

void DeclarationAnalyzer::collectConstantDependencies(
    const ast::ExprAST& declaration,
    std::set<const ast::ExprAST*>& visitedDeclarations,
    std::vector<ConstantDependency>& dependencies) {
  if (!visitedDeclarations.insert(&declaration).second) {
    return;
  }
  if (const auto* alias =
          dynamic_cast<const ast::DeclareTypeAST*>(&declaration)) {
    collectConstantDependencies(alias->getTypeAnnotation(), visitedDeclarations,
                                dependencies);
  } else if (const auto* variable =
                 dynamic_cast<const ast::VariableCreationAST*>(&declaration)) {
    if (variable->hasTypeAnnotation()) {
      collectConstantDependencies(*variable->getTypeAnnotation(),
                                  visitedDeclarations, dependencies);
    }
  } else if (const auto* enumeration =
                 dynamic_cast<const ast::EnumDefinitionAST*>(&declaration)) {
    if (!enumeration->isGeneric()) {
      collectConstantDependencies(*enumeration, visitedDeclarations,
                                  dependencies);
    }
  } else if (const auto* function =
                 dynamic_cast<const ast::FunctionAST*>(&declaration)) {
    if (!ctx_.state().prototypes.isTemplate(function->getProto())) {
      collectConstantDependencies(*function, visitedDeclarations, dependencies);
    }
  } else if (const auto* interface =
                 dynamic_cast<const ast::InterfaceDefinitionAST*>(
                     &declaration)) {
    if (interface->getParent()) {
      collectConstantDependencies(*interface->getParent(), visitedDeclarations,
                                  dependencies);
    }
    for (const auto& field : interface->getFields()) {
      collectConstantDependencies(field.type, visitedDeclarations,
                                  dependencies);
    }
    for (const auto& method : interface->getMethods()) {
      collectConstantDependencies(*method.function, visitedDeclarations,
                                  dependencies);
    }
  } else if (const auto* definition =
                 dynamic_cast<const ast::ClassDefinitionAST*>(&declaration)) {
    for (const auto& interface : definition->getImplementedInterfaces()) {
      collectConstantDependencies(ast::TypeAnnotation(interface.name),
                                  visitedDeclarations, dependencies);
      for (const auto& argument : interface.typeArguments) {
        collectConstantDependencies(argument, visitedDeclarations,
                                    dependencies);
      }
    }
    for (const auto& field : definition->getFields()) {
      collectConstantDependencies(field.type, visitedDeclarations,
                                  dependencies);
    }
    for (const auto& method : definition->getMethods()) {
      collectConstantDependencies(*method.function, visitedDeclarations,
                                  dependencies);
    }
  }
}

void DeclarationAnalyzer::collectConstantDependencies(
    const ast::FunctionAST& function,
    std::set<const ast::ExprAST*>& visitedDeclarations,
    std::vector<ConstantDependency>& dependencies) {
  SemanticContext::SourceFileGuard file(ctx_, function.getSourceFileId());
  const auto& prototype = function.getProto();
  for (const auto& [name, type] : prototype.getArgs()) {
    collectConstantDependencies(type, visitedDeclarations, dependencies);
  }
  if (prototype.hasReturnType()) {
    collectConstantDependencies(*prototype.getReturnType(), visitedDeclarations,
                                dependencies);
  }
}

void DeclarationAnalyzer::collectConstantDependencies(
    const ast::EnumDefinitionAST& enumeration,
    std::set<const ast::ExprAST*>& visitedDeclarations,
    std::vector<ConstantDependency>& dependencies) {
  for (const auto& variant : enumeration.getVariants()) {
    for (const auto& payload : variant.payloadTypes) {
      collectConstantDependencies(payload, visitedDeclarations, dependencies);
    }
  }
}

void DeclarationAnalyzer::collectConstantDependenciesInDefinitionScope(
    const ast::ExprAST& declaration, SemanticScope* definitionScope,
    std::set<const ast::ExprAST*>& visitedDeclarations,
    std::vector<ConstantDependency>& dependencies) {
  SemanticContext::ScopeSwitchGuard scope(ctx_, definitionScope);
  SemanticContext::SourceFileGuard file(ctx_, declaration.getSourceFileId());
  collectConstantDependencies(declaration, visitedDeclarations, dependencies);
}

bool DeclarationAnalyzer::deferDeclaration(ast::ExprAST& declaration) {
  // Imported contracts already carry concrete dimensions. Source collection,
  // including direct pass callers, records unresolved contracts without bodies.
  if (sema_.phase() == SemanticAnalysisPhase::PrepareImports ||
      declaration.isPrecompiled()) {
    return false;
  }
  std::set<const ast::ExprAST*> visitedDeclarations;
  std::vector<ConstantDependency> dependencies;
  collectConstantDependencies(declaration, visitedDeclarations, dependencies);
  const auto* variable =
      dynamic_cast<const ast::VariableCreationAST*>(&declaration);
  const bool inferred = variable && !variable->hasTypeAnnotation();
  const bool pending = inferred || !dependencies.empty();
  if (!pending) {
    return false;
  }
  const auto id = ctx_.declarationRegistry().getDeclarationId(declaration);
  if (pendingDeclarations_
          .emplace(id,
                   PendingDeclaration{
                       &declaration, ctx_.scope(), std::move(dependencies), {}})
          .second) {
    pendingDeclarationOrder_.push_back(id);
    ctx_.declarationRegistry().setDeclarationState(id,
                                                   DeclarationState::Pending);
  }
  return true;
}

void DeclarationAnalyzer::resolvePendingDeclaration(
    const ast::ExprAST& declaration) {
  auto& registry = ctx_.declarationRegistry();
  const auto id = registry.getDeclarationId(declaration);
  const auto found = pendingDeclarations_.find(id);
  if (found == pendingDeclarations_.end() ||
      registry.isDeclarationDeclared(id)) {
    return;
  }
  auto& pending = found->second;
  if (registry.getDeclarationState(id) == DeclarationState::Failed) {
    if (pending.failure) {
      std::rethrow_exception(pending.failure);
    }
    support::logAndThrowError("Declaration resolution previously failed",
                              declaration.getLocation());
  }
  if (ctx_.isCollectingDeclarations()) {
    support::logAndThrowError(
        "Unresolved compile-time declaration dependency during collection",
        declaration.getLocation());
  }
  if (registry.getDeclarationState(id) == DeclarationState::Resolving) {
    std::string chain;
    for (const auto* dependency : resolvingDeclarations_) {
      chain += dependency->toString() + " -> ";
    }
    support::logAndThrowError("Compile-time declaration dependency cycle: " +
                                  chain + declaration.toString(),
                              declaration.getLocation());
  }
  registry.setDeclarationState(id, DeclarationState::Resolving);
  resolvingDeclarations_.push_back(&declaration);
  auto restore =
      llvm::make_scope_exit([&] { resolvingDeclarations_.pop_back(); });
  SemanticContext::ScopeSwitchGuard scope(ctx_, pending.scope);
  SemanticContext::SourceFileGuard file(ctx_, declaration.getSourceFileId());
  SemanticContext::LocationGuard location(ctx_, declaration.getLocation());
  try {
    for (const auto& dependency : pending.constants) {
      SemanticContext::ScopeSwitchGuard definitionScope(ctx_, dependency.scope);
      SemanticContext::SourceFileGuard definitionFile(ctx_,
                                                      dependency.sourceFile);
      sema_.typeResolver().resolveArrayDimension(*dependency.dimension);
    }
    resolveDeclarationContract(*pending.syntax);
    registry.setDeclarationState(id, DeclarationState::Declared);
  } catch (...) {
    pending.failure = std::current_exception();
    registry.setDeclarationState(id, DeclarationState::Failed);
    throw;
  }
}

void DeclarationAnalyzer::resolvePendingDeclarations() {
  for (size_t index = 0; index < pendingDeclarationOrder_.size(); ++index) {
    resolvePendingDeclaration(
        *pendingDeclarations_.at(pendingDeclarationOrder_[index]).syntax);
  }
}

void DeclarationAnalyzer::requireFunctionSignatures(const std::string& name) {
  if (sema_.phase() != SemanticAnalysisPhase::EvaluateConstants) {
    return;
  }
  /** Complete the pending overloads owned by a particular lookup scope. */
  auto completeInScope = [&](SemanticScope* scope,
                             const std::string& baseName) {
    bool found = false;
    for (size_t index = 0; index < pendingDeclarationOrder_.size(); ++index) {
      const auto id = pendingDeclarationOrder_[index];
      const auto& pending = pendingDeclarations_.at(id);
      const auto* function =
          dynamic_cast<const ast::FunctionAST*>(pending.syntax);
      if (function && function->getProto().getName() == baseName &&
          pending.scope == scope) {
        resolvePendingDeclaration(*function);
        found = true;
      }
    }
    return found;
  };
  if (const auto dot = name.rfind('.'); dot != std::string::npos) {
    if (auto* scope = ctx_.lookupModuleScope(name.substr(0, dot))) {
      completeInScope(scope, name.substr(dot + 1));
    }
    return;
  }
  for (auto* scope = ctx_.scope(); scope; scope = scope->lookupParent()) {
    if (scope->variables.contains(name)) {
      return;
    }
    if (completeInScope(scope, name) || scope->functions.hasName(name)) {
      return;
    }
    bool imported = false;
    for (const auto& binding : scope->importBindings) {
      if (binding.sourceScope && scope->admitsImport(binding.sourceFileId) &&
          (binding.isWildcard || binding.localName == name)) {
        imported |=
            completeInScope(binding.sourceScope,
                            binding.isWildcard ? name : binding.sourceName);
      }
    }
    if (imported) {
      return;
    }
  }
}

size_t DeclarationAnalyzer::pendingDeclarationCount() const {
  size_t count = 0;
  for (const auto& [id, declaration] : pendingDeclarations_) {
    count += !ctx_.declarationRegistry().isDeclarationDeclared(id);
  }
  return count;
}

}  // namespace sun::semantic_analysis
