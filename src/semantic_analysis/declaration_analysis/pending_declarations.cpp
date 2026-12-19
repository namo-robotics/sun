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
#include "types/interface_type.h"

/** Prepares declarations without entering bodies during initial collection. */
namespace sun::semantic_analysis {

void DeclarationAnalyzer::collectConstantDependencies(
    const ast::TypeAnnotation& annotation,
    std::set<const ast::ExprAST*>& visited,
    std::vector<ConstantDependency>& dependencies) {
  for (const auto& dimension : annotation.arrayDimensions) {
    if (!dimension.size) {
      dependencies.push_back(
          {&dimension, ctx_.scope(), ctx_.currentSourceFileId()});
    }
  }
  if (annotation.elementType) {
    collectConstantDependencies(*annotation.elementType, visited, dependencies);
  }
  if (annotation.returnType) {
    collectConstantDependencies(*annotation.returnType, visited, dependencies);
  }
  for (const auto& parameter : annotation.paramTypes) {
    collectConstantDependencies(*parameter, visited, dependencies);
  }
  for (const auto& argument : annotation.typeArguments) {
    collectConstantDependencies(*argument, visited, dependencies);
  }
  for (auto* scope = ctx_.scope(); scope; scope = scope->parent) {
    if (scope->typeAliases.contains(annotation.baseName)) {
      return;
    }
    if (auto found = scope->typeAliasDeclarations.find(annotation.baseName);
        found != scope->typeAliasDeclarations.end()) {
      SemanticContext::ScopeSwitchGuard definitionScope(ctx_, scope);
      SemanticContext::SourceFileGuard file(ctx_,
                                            found->second->getSourceFileId());
      collectDeclarationConstantDependencies(*found->second, visited,
                                             dependencies);
      return;
    }
  }
  if (const auto interfaceType = ctx_.lookupInterface(annotation.baseName)) {
    const auto found =
        ctx_.interfaceDefinitions.find(interfaceType->getDeclarationId());
    if (found != ctx_.interfaceDefinitions.end()) {
      SemanticContext::ScopeSwitchGuard scope(ctx_, found->second.scope);
      SemanticContext::SourceFileGuard file(
          ctx_, found->second.node->getSourceFileId());
      collectDeclarationConstantDependencies(*found->second.node, visited,
                                             dependencies);
    }
  } else if (const auto* generic =
                 ctx_.lookupGenericInterface(annotation.baseName)) {
    const auto definitionScope = generic->definitionScope.lock();
    SemanticContext::ScopeSwitchGuard scope(ctx_, definitionScope.get());
    SemanticContext::SourceFileGuard file(ctx_,
                                          generic->AST->getSourceFileId());
    collectDeclarationConstantDependencies(*generic->AST, visited,
                                           dependencies);
  }
  if (!annotation.typeArguments.empty()) {
    if (const auto* generic = ctx_.lookupGenericClass(annotation.baseName)) {
      const auto definitionScope = generic->definitionScope.lock();
      SemanticContext::ScopeSwitchGuard scope(ctx_, definitionScope.get());
      SemanticContext::SourceFileGuard file(ctx_,
                                            generic->AST->getSourceFileId());
      collectDeclarationConstantDependencies(*generic->AST, visited,
                                             dependencies);
    }
  }
}

void DeclarationAnalyzer::collectDeclarationConstantDependencies(
    const ast::ExprAST& declaration, std::set<const ast::ExprAST*>& visited,
    std::vector<ConstantDependency>& dependencies) {
  if (!visited.insert(&declaration).second) {
    return;
  }
  /** Inspect a callable's signature without looking at any body statements. */
  auto collectSignature = [&](const ast::FunctionAST& function) {
    SemanticContext::SourceFileGuard file(ctx_, function.getSourceFileId());
    const auto& prototype = function.getProto();
    for (const auto& [name, type] : prototype.getArgs()) {
      collectConstantDependencies(type, visited, dependencies);
    }
    if (prototype.hasReturnType()) {
      collectConstantDependencies(*prototype.getReturnType(), visited,
                                  dependencies);
    }
  };
  if (const auto* alias =
          dynamic_cast<const ast::DeclareTypeAST*>(&declaration)) {
    collectConstantDependencies(alias->getTypeAnnotation(), visited,
                                dependencies);
  } else if (const auto* variable =
                 dynamic_cast<const ast::VariableCreationAST*>(&declaration)) {
    if (variable->hasTypeAnnotation()) {
      collectConstantDependencies(*variable->getTypeAnnotation(), visited,
                                  dependencies);
    }
  } else if (const auto* enumeration =
                 dynamic_cast<const ast::EnumDefinitionAST*>(&declaration)) {
    if (!enumeration->isGeneric()) {
      for (const auto& variant : enumeration->getVariants()) {
        for (const auto& payload : variant.payloadTypes) {
          collectConstantDependencies(payload, visited, dependencies);
        }
      }
    }
  } else if (const auto* function =
                 dynamic_cast<const ast::FunctionAST*>(&declaration)) {
    if (!ctx_.state().prototypes.isTemplate(function->getProto())) {
      collectSignature(*function);
    }
  } else if (const auto* interface =
                 dynamic_cast<const ast::InterfaceDefinitionAST*>(
                     &declaration)) {
    if (interface->getParent()) {
      collectConstantDependencies(*interface->getParent(), visited,
                                  dependencies);
    }
    for (const auto& field : interface->getFields()) {
      collectConstantDependencies(field.type, visited, dependencies);
    }
    for (const auto& method : interface->getMethods()) {
      collectSignature(*method.function);
    }
  } else if (const auto* definition =
                 dynamic_cast<const ast::ClassDefinitionAST*>(&declaration)) {
    for (const auto& interface : definition->getImplementedInterfaces()) {
      collectConstantDependencies(ast::TypeAnnotation(interface.name), visited,
                                  dependencies);
      for (const auto& argument : interface.typeArguments) {
        collectConstantDependencies(argument, visited, dependencies);
      }
    }
    for (const auto& field : definition->getFields()) {
      collectConstantDependencies(field.type, visited, dependencies);
    }
    for (const auto& method : definition->getMethods()) {
      collectSignature(*method.function);
    }
  }
}

bool DeclarationAnalyzer::deferDeclaration(ast::ExprAST& declaration,
                                           std::function<void()> prepare) {
  // Imported contracts already carry concrete dimensions. Source collection,
  // including direct pass callers, records unresolved contracts without bodies.
  if (sema_.phase() == SemanticAnalysisPhase::PrepareImports ||
      declaration.isPrecompiled()) {
    return false;
  }
  std::set<const ast::ExprAST*> visited;
  std::vector<ConstantDependency> dependencies;
  collectDeclarationConstantDependencies(declaration, visited, dependencies);
  const auto* variable =
      dynamic_cast<const ast::VariableCreationAST*>(&declaration);
  const bool inferred = variable && !variable->hasTypeAnnotation();
  const bool pending = inferred || !dependencies.empty();
  if (!pending) {
    return false;
  }
  if (pendingDeclarations_
          .emplace(&declaration,
                   PendingDeclaration{ctx_.scope(), std::move(prepare),
                                      std::move(dependencies)})
          .second) {
    pendingDeclarationOrder_.push_back(&declaration);
  }
  return true;
}

void DeclarationAnalyzer::requirePreparedDeclaration(
    const ast::ExprAST& declaration) {
  const auto found = pendingDeclarations_.find(&declaration);
  if (found == pendingDeclarations_.end() ||
      found->second.state == PreparationState::Ready) {
    return;
  }
  auto& pending = found->second;
  if (pending.state == PreparationState::Failed) {
    support::logAndThrowError("Declaration preparation previously failed",
                              declaration.getLocation());
  }
  if (ctx_.isCollectingDeclarations()) {
    support::logAndThrowError(
        "Unresolved compile-time declaration dependency during collection",
        declaration.getLocation());
  }
  if (pending.state == PreparationState::Resolving) {
    std::string chain;
    for (const auto* dependency : preparingDeclarations_) {
      chain += dependency->toString() + " -> ";
    }
    support::logAndThrowError("Compile-time declaration dependency cycle: " +
                                  chain + declaration.toString(),
                              declaration.getLocation());
  }
  pending.state = PreparationState::Resolving;
  preparingDeclarations_.push_back(&declaration);
  auto restore =
      llvm::make_scope_exit([&] { preparingDeclarations_.pop_back(); });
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
    pending.prepare();
    pending.state = PreparationState::Ready;
  } catch (...) {
    pending.state = PreparationState::Failed;
    throw;
  }
}

void DeclarationAnalyzer::resolvePendingDeclarations() {
  for (size_t index = 0; index < pendingDeclarationOrder_.size(); ++index) {
    requirePreparedDeclaration(*pendingDeclarationOrder_[index]);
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
      const auto* syntax = pendingDeclarationOrder_[index];
      const auto* function = dynamic_cast<const ast::FunctionAST*>(syntax);
      if (function && function->getProto().getName() == baseName &&
          pendingDeclarations_.at(syntax).scope == scope) {
        requirePreparedDeclaration(*function);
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
  for (const auto& [syntax, declaration] : pendingDeclarations_) {
    count += declaration.state != PreparationState::Ready;
  }
  return count;
}

}  // namespace sun::semantic_analysis
