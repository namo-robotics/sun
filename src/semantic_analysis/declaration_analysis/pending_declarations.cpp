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
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "support/error.h"

/** Prepares declarations without entering bodies during initial collection. */
namespace sun::semantic_analysis {

void DeclarationAnalyzer::enterDependencyParameterScope(
    const ast::SourceDeclaration& declaration,
    const std::vector<ast::TypeParameter>& parameters) {
  if (parameters.empty()) {
    return;
  }
  auto& registry = ctx_.declarationRegistry();
  const auto& identity = registry.getDeclarationIdentity(declaration);
  std::vector<sun::types::TypePtr> bindings;
  for (size_t index = 0; index < parameters.size(); ++index) {
    bindings.push_back(makeTypeParameter(parameters[index], registry,
                                         identity.typeParameters.at(index)));
  }
  ctx_.enterTypeParamScope(ast::typeParameterNames(parameters), bindings);
}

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
  const auto declaration = ctx_.scope()->lookupTypeDeclaration(
      annotation.baseName, ctx_.declarationRegistry());
  if (!declaration || !declaration->syntax) {
    return;
  }
  if (declaration->kind == DeclarationKind::Enum) {
    const auto& enumeration =
        static_cast<const ast::EnumDefinitionAST&>(*declaration->syntax);
    if (enumeration.isGeneric()) {
      if (annotation.typeArguments.empty() ||
          !visitedDeclarations.insert(&enumeration).second) {
        return;
      }
      SemanticContext::ScopeSwitchGuard scope(ctx_, declaration->definitionScope);
      SemanticContext::SourceFileGuard file(ctx_, enumeration.getSourceFileId());
      collectConstantDependencies(enumeration, visitedDeclarations, dependencies);
      return;
    }
  } else if (declaration->kind == DeclarationKind::Class &&
             annotation.typeArguments.empty() &&
             static_cast<const ast::ClassDefinitionAST&>(*declaration->syntax)
                 .isGeneric()) {
    return;
  }
  collectConstantDependenciesInDefinitionScope(
      *declaration->syntax, declaration->definitionScope, visitedDeclarations,
      dependencies);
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
    SemanticContext::ScopeSwitchGuard parameterScope(ctx_, ctx_.scope());
    enterDependencyParameterScope(interface->sourceDeclaration(),
                                  interface->getTypeParameters());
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
    SemanticContext::ScopeSwitchGuard parameterScope(ctx_, ctx_.scope());
    enterDependencyParameterScope(definition->sourceDeclaration(),
                                  definition->getTypeParameters());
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
  SemanticContext::ScopeSwitchGuard parameterScope(ctx_, ctx_.scope());
  enterDependencyParameterScope(prototype.sourceDeclaration(),
                                prototype.getTypeParameters());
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
  SemanticContext::ScopeSwitchGuard parameterScope(ctx_, ctx_.scope());
  enterDependencyParameterScope(enumeration.sourceDeclaration(),
                                enumeration.getTypeParameters());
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

std::vector<DeclarationAnalyzer::ConstantDependency>
DeclarationAnalyzer::getConstantDependencies(const ast::ExprAST& declaration) {
  // Imported contracts already carry concrete dimensions. Source collection,
  // including direct pass callers, records unresolved contracts without bodies.
  if (sema_.phase() == SemanticAnalysisPhase::PrepareImports ||
      declaration.isPrecompiled()) {
    return {};
  }
  std::set<const ast::ExprAST*> visitedDeclarations;
  std::vector<ConstantDependency> dependencies;
  collectConstantDependencies(declaration, visitedDeclarations, dependencies);
  return dependencies;
}

bool DeclarationAnalyzer::requiresDeferredTypeInference(
    const ast::ExprAST& declaration) const {
  if (sema_.phase() == SemanticAnalysisPhase::PrepareImports ||
      declaration.isPrecompiled()) {
    return false;
  }
  const auto* variable =
      dynamic_cast<const ast::VariableCreationAST*>(&declaration);
  return variable && !variable->hasTypeAnnotation();
}

void DeclarationAnalyzer::deferDeclaration(
    ast::ExprAST& declaration,
    std::vector<ConstantDependency> dependencies) {
  const auto id = ctx_.declarationRegistry().getDeclarationId(declaration);
  if (pendingDeclarations_
          .emplace(id,
                   PendingDeclaration{
                       &declaration, ctx_.scope(), std::move(dependencies)})
          .second) {
    pendingDeclarationQueue_.push_back(id);
    ctx_.declarationRegistry().setDeclarationState(id,
                                                   DeclarationState::Pending);
  }
}

void DeclarationAnalyzer::rethrowDeclarationFailure(
    DeclarationId declaration) const {
  if (const auto failure = declarationFailures_.find(declaration);
      failure != declarationFailures_.end()) {
    std::rethrow_exception(failure->second);
  }
}

void DeclarationAnalyzer::resolvePendingDeclaration(
    const ast::ExprAST& declaration) {
  auto& registry = ctx_.declarationRegistry();
  const auto id = registry.getDeclarationId(declaration);
  rethrowDeclarationFailure(id);
  const auto found = pendingDeclarations_.find(id);
  if (found == pendingDeclarations_.end()) {
    return;
  }
  auto& pending = found->second;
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
  /** Remove finished work and restore the dependency chain on either outcome. */
  auto finishResolution = llvm::make_scope_exit([&] {
    pendingDeclarations_.erase(id);
    resolvingDeclarations_.pop_back();
  });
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
    declarationFailures_.try_emplace(id, std::current_exception());
    registry.setDeclarationState(id, DeclarationState::Failed);
    throw;
  }
}

void DeclarationAnalyzer::resolvePendingDeclarations() {
  if (!declarationFailures_.empty()) {
    std::rethrow_exception(declarationFailures_.begin()->second);
  }
  while (!pendingDeclarationQueue_.empty()) {
    const auto id = pendingDeclarationQueue_.front();
    /** Consume the ID after prerequisite signature lookup stops needing it. */
    auto consume = llvm::make_scope_exit(
        [&] { pendingDeclarationQueue_.pop_front(); });
    if (const auto pending = pendingDeclarations_.find(id);
        pending != pendingDeclarations_.end()) {
      resolvePendingDeclaration(*pending->second.syntax);
    }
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
    for (size_t index = 0; index < pendingDeclarationQueue_.size(); ++index) {
      const auto id = pendingDeclarationQueue_[index];
      const auto task = pendingDeclarations_.find(id);
      if (task == pendingDeclarations_.end()) {
        continue;
      }
      const auto& pending = task->second;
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
  return pendingDeclarations_.size();
}

}  // namespace sun::semantic_analysis
