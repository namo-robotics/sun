/** Collects class shapes and signatures before definition analysis. */
#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/prototype_ast.h"
#include "ast/using_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/declaration_analysis/declaration_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/passes/import_traversal.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/error.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/function_type.h"
#include "types/pointer_types.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_factory.h"

using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ClassDefinitionAST;
using sun::ast::FunctionAST;
using sun::ast::ModuleAST;
using sun::ast::MoonScopeAST;
using sun::ast::PrototypeAST;
using sun::ast::VariableCreationAST;
using sun::support::logAndThrowError;

/** Collects declarations before analyzing their definitions. */
namespace sun::semantic_analysis {

void DeclarationAnalyzer::collectDeclarations(BlockExprAST& block) {
  // Only hoist at module level (not inside function bodies where captures
  // and local variable ordering matter)
  if (!ctx_.isAtModuleLevel()) {
    return;
  }

  SemanticContext::CollectDeclarationsGuard collection(ctx_);
  collectDeclarationContracts(block);
}

void DeclarationAnalyzer::bindImports(BlockExprAST& block) {
  // Bind this block's imports before anything in it is resolved. Declaration
  // order does not matter at module level, and a merged bundle places every
  // file-level `using` after the modules it precedes in source, so the
  // nested modules, class shapes and signatures below must not depend on
  // where the `using` sits. Type registration already created every module
  // scope, so the bindings resolve now.
  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    if (expr->getType() == ASTNodeType::USING) {
      registerUsing(static_cast<sun::ast::UsingAST&>(*expr));
    }
  }

  // Bind parent imports before visiting child modules.
  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    switch (expr->getType()) {
      case ASTNodeType::MODULE: {
        auto& nsDecl = static_cast<ModuleAST&>(*expr);
        SemanticContext::ScopeSwitchGuard restore(ctx_, ctx_.scope());
        ctx_.enterModuleScope(nsDecl.getName());
        bindImports(const_cast<BlockExprAST&>(nsDecl.getBody()));
        break;
      }
      case ASTNodeType::MOON_SCOPE: {
        // The bundle being built: its sources are collected here, in
        // declaration order with everything else, under the bundle's hash.
        // Imported bundles were completed by import preparation.
        auto& moonScope = static_cast<MoonScopeAST&>(*expr);
        if (!moonScope.isOwnBundle()) {
          break;
        }
        SemanticContext::ScopeSwitchGuard restore(ctx_, ctx_.scope());
        ctx_.enterModuleScope(moonScope.getContentHash());
        bindImports(const_cast<BlockExprAST&>(moonScope.getBody()));
        break;
      }
      default:
        break;
    }
  }
}

void DeclarationAnalyzer::mergePartialClasses(BlockExprAST& block) {
  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    switch (expr->getType()) {
      case ASTNodeType::CLASS_DEFINITION: {
        sema_.classes().mergeSourcePartialClass(
            static_cast<ClassDefinitionAST&>(*expr));
        break;
      }
      case ASTNodeType::MODULE: {
        auto& nsDecl = static_cast<ModuleAST&>(*expr);
        SemanticContext::ScopeSwitchGuard restore(ctx_, ctx_.scope());
        ctx_.enterModuleScope(nsDecl.getName());
        mergePartialClasses(const_cast<BlockExprAST&>(nsDecl.getBody()));
        break;
      }
      case ASTNodeType::MOON_SCOPE: {
        // The bundle being built: its sources are collected here, in
        // declaration order with everything else, under the bundle's hash.
        // Imported bundles were completed by import preparation.
        auto& moonScope = static_cast<MoonScopeAST&>(*expr);
        if (!moonScope.isOwnBundle()) {
          break;
        }
        SemanticContext::ScopeSwitchGuard restore(ctx_, ctx_.scope());
        ctx_.enterModuleScope(moonScope.getContentHash());
        mergePartialClasses(const_cast<BlockExprAST&>(moonScope.getBody()));
        break;
      }
      default:
        break;
    }
  }
}

void DeclarationAnalyzer::resolveDeclarationContract(
    ast::ExprAST& declaration) {
  switch (declaration.getType()) {
    case ASTNodeType::DECLARE_TYPE:
      prepareTypeDeclaration(static_cast<ast::DeclareTypeAST&>(declaration));
      break;
    case ASTNodeType::CLASS_DEFINITION:
      sema_.classes().resolveClassContract(
          static_cast<ClassDefinitionAST&>(declaration));
      break;
    case ASTNodeType::INTERFACE_DEFINITION:
      sema_.interfaces().completeInterfaceShape(
          ctx_.declarationRegistry().getDeclarationId(declaration));
      break;
    case ASTNodeType::ENUM_DEFINITION: {
      auto& definition = static_cast<ast::EnumDefinitionAST&>(declaration);
      sema_.enums().analyzeEnumDefinition(definition);
      if (definition.isGeneric()) {
        sema_.builder().beginDeclarationConstruction(definition);
      }
      break;
    }
    case ASTNodeType::VARIABLE_CREATION: {
      auto& variable = static_cast<VariableCreationAST&>(declaration);
      if (variable.hasTypeAnnotation()) {
        collectSourceVariable(variable);
      } else {
        analyzeVariableCreation(variable);
      }
      break;
    }
    case ASTNodeType::FUNCTION:
      collectFunctionSignature(static_cast<FunctionAST&>(declaration));
      break;
    default:
      logAndThrowError("Unsupported declaration kind for contract resolution",
                       declaration.getLocation());
  }
}

void DeclarationAnalyzer::tryResolveDeclarationContract(
    ast::ExprAST& declaration) {
  auto& registry = ctx_.declarationRegistry();
  const auto id = registry.getDeclarationId(declaration);
  rethrowDeclarationFailure(id);
  try {
    auto constantDependencies = getConstantDependencies(declaration);
    if (!constantDependencies.empty()) {
      deferDeclaration(declaration, std::move(constantDependencies));
      return;
    }
    if (requiresDeferredTypeInference(declaration)) {
      deferDeclaration(declaration, {});
      return;
    }
    resolveDeclarationContract(declaration);
    registry.setDeclarationState(id, DeclarationState::Declared);
  } catch (...) {
    declarationFailures_.try_emplace(id, std::current_exception());
    registry.setDeclarationState(id, DeclarationState::Failed);
    throw;
  }
}

void DeclarationAnalyzer::collectDeclarationContracts(BlockExprAST& block) {
  for (const auto& expression : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_,
                                                expression->getSourceFileId());
    if (auto* declaration =
            dynamic_cast<sun::ast::DeclareTypeAST*>(expression.get())) {
      tryResolveDeclarationContract(*declaration);
    } else if (auto* module = dynamic_cast<ModuleAST*>(expression.get())) {
      sema_.builder().beginDeclarationConstruction(*module);
      SemanticContext::ScopeSwitchGuard restore(ctx_, ctx_.scope());
      ctx_.enterModuleScope(module->getName());
      collectDeclarationContracts(const_cast<BlockExprAST&>(module->getBody()));
    } else if (auto* moon = dynamic_cast<MoonScopeAST*>(expression.get());
               moon && moon->isOwnBundle()) {
      sema_.builder().beginDeclarationConstruction(*moon);
      SemanticContext::ScopeSwitchGuard restore(ctx_, ctx_.scope());
      ctx_.enterModuleScope(moon->getContentHash());
      collectDeclarationContracts(const_cast<BlockExprAST&>(moon->getBody()));
    }
  }

  // Resolve every concrete interface, including interfaces no other declaration
  // references. Interfaces with value-dependent members join the pending queue.
  for (const auto& expression : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_,
                                                expression->getSourceFileId());
    if (const auto* definition =
            dynamic_cast<const ast::InterfaceDefinitionAST*>(
                expression.get())) {
      if (definition->isGeneric()) {
        sema_.builder().beginDeclarationConstruction(*definition);
      } else {
        sema_.interfaces().ensureInterfaceShape(
            ctx_.declarationRegistry().getDeclarationId(*definition));
      }
    }
  }

  // Register class shapes (fields + method signatures) for the
  // non-generic classes. Function signatures collected below
  // may instantiate generic classes, and those specializations' method bodies
  // may call methods of any class in this block — so every class's methods
  // must be known before any signature is resolved.
  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    if (expr->getType() != ASTNodeType::CLASS_DEFINITION) {
      continue;
    }
    auto& classDef = static_cast<ClassDefinitionAST&>(*expr);
    if (classDef.isPartial()) {
      continue;
    }
    if (classDef.isGeneric()) {
      sema_.builder().beginDeclarationConstruction(classDef);
      continue;
    }
    if (ctx_.declarationRegistry().isClassShapePrepared(
            ctx_.declarationRegistry().getDeclarationId(classDef))) {
      continue;
    }
    auto classType = ctx_.lookupClass(classDef.getName());
    if (!classType) {
      continue;
    }
    // A duplicate name resolves to the first declaration. Body checking
    // reports the duplicate; do not register its fields on that first type.
    if (classType->getDeclarationId() !=
        ctx_.declarationRegistry().getDeclarationId(classDef)) {
      continue;
    }
    tryResolveDeclarationContract(classDef);
  }

  // Register functions (signatures only, no body analysis).
  // Types are now available for parameter/return type resolution.
  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    if (expr->getType() == ASTNodeType::ENUM_DEFINITION) {
      auto& definition = static_cast<ast::EnumDefinitionAST&>(*expr);
      tryResolveDeclarationContract(definition);
      continue;
    }
    if (expr->getType() == ASTNodeType::VARIABLE_CREATION) {
      auto& variable = static_cast<VariableCreationAST&>(*expr);
      if (variable.isCExtern()) {
        collectExternVariable(variable);
      } else if (variable.isPrecompiled()) {
        registerImportedVariable(variable);
      } else {
        tryResolveDeclarationContract(variable);
      }
      continue;
    }

    if (expr->getType() == ASTNodeType::FUNCTION) {
      auto& function = static_cast<FunctionAST&>(*expr);
      tryResolveDeclarationContract(function);
    }
  }
}

// Register a named, non-lambda function's signature (no body analysis) in
// the current scope. Templates were registered by TypeRegistrationPass.
void DeclarationAnalyzer::collectFunctionSignature(FunctionAST& func) {
  SemanticContext::SourceFileGuard sourceFile(ctx_, func.getSourceFileId());
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  // Skip lambdas and anonymous functions
  if (proto.getName().empty()) {
    return;
  }

  // Generic and parameter-pack templates were registered before resolution.
  if (ctx_.state().prototypes.isTemplate(proto)) {
    sema_.builder().beginDeclarationConstruction(func);
    return;
  }

  std::vector<TypePtr> paramTypes;
  for (auto& [argName, argType] : proto.getMutableArgs()) {
    paramTypes.push_back(sema_.typeResolver().typeAnnotationToType(argType));
  }
  TypePtr returnType = Types::Void();
  if (proto.hasReturnType()) {
    returnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
  }

  if (func.isCExtern()) {
    registerNativeFunction(proto, paramTypes, returnType);
  }

  const auto& qualifiedName = ctx_.expressionFacts().name(proto);

  // Minimal FunctionInfo (no captures — those require body analysis)
  FunctionInfo info;
  info.returnType = returnType;
  info.paramTypes = std::move(paramTypes);
  info.qualifiedName = qualifiedName;
  info.declarationId = ctx_.declarationRegistry().getDeclarationId(proto);
  info.canThrow = proto.canThrow();
  info.isCVariadic = proto.isCVariadic();
  info.isCExtern = func.isCExtern();
  info.isForwardDeclaration =
      func.isExtern() && !func.isCExtern() && !func.isPrecompiled();
  info.visibility = func.getVisibility();

  ctx_.currentScope().declareFunction(qualifiedName.baseName, info,
                                      ctx_.currentLocation());
  sema_.builder().beginFunctionDeclarationConstruction(func, info);
}

/** Recognizes types that consistently cross the C boundary as a plain pointer.
 * For example, ref i32 is a pointer, while ref array<i32> is an array view.
 * Interface references are excluded because their return representation is a
 * fat pointer. This checks representation, not pointee validity for FFI.
 * @param type Resolved native parameter or result type.
 * @return Whether pointer-contract differences may be treated as warnings. */
static bool hasPlainPointerRepresentation(const TypePtr& type) {
  if (type->isRawPointer()) {
    return true;
  }
  if (!type->isReference()) {
    return false;
  }
  const auto& reference = static_cast<const sun::types::ReferenceType&>(*type);
  return !reference.isUnsizedArrayRef() &&
         !reference.getReferencedType()->isInterface();
}

/** Compare native type structure without equating unrelated Sun declarations.
 * Visited pairs terminate comparisons of recursive native record pointers.
 * For example, independent mirrors of the same C record compare structurally.
 * @param first Previously declared type.
 * @param second Newly declared type.
 * @param seen Type pairs already visited in this comparison.
 * @param ignorePointees Whether ordinary address pointees may differ.
 * @return Whether the structures agree under the selected pointer policy. */
static bool compatibleNativeTypes(
    const TypePtr& first, const TypePtr& second,
    std::vector<std::pair<const sun::types::Type*, const sun::types::Type*>>&
        seen,
    bool ignorePointees) {
  if (ignorePointees && hasPlainPointerRepresentation(first) &&
      hasPlainPointerRepresentation(second)) {
    return true;
  }
  // Sun assignability may equate a raw pointer with a fat static pointer;
  // native declarations must compare their representation categories first.
  if (first->getKind() != second->getKind()) {
    return false;
  }
  if (first.get() == second.get()) {
    return true;
  }
  const auto pair = std::make_pair(first.get(), second.get());
  for (const auto& visited : seen) {
    if (visited.first == pair.first && visited.second == pair.second) {
      return true;
    }
  }
  seen.emplace_back(pair);
  if (first->isReference()) {
    const auto& a = static_cast<const sun::types::ReferenceType&>(*first);
    const auto& b = static_cast<const sun::types::ReferenceType&>(*second);
    return a.isMutable() == b.isMutable() &&
           compatibleNativeTypes(a.getReferencedType(), b.getReferencedType(),
                                 seen, ignorePointees);
  }
  if (first->isRawPointer()) {
    const auto& a = static_cast<const sun::types::RawPointerType&>(*first);
    const auto& b = static_cast<const sun::types::RawPointerType&>(*second);
    return compatibleNativeTypes(a.getPointeeType(), b.getPointeeType(), seen,
                                 ignorePointees);
  }
  if (first->isStaticPointer()) {
    const auto& a = static_cast<const sun::types::StaticPointerType&>(*first);
    const auto& b = static_cast<const sun::types::StaticPointerType&>(*second);
    return compatibleNativeTypes(a.getPointeeType(), b.getPointeeType(), seen,
                                 ignorePointees);
  }
  if (first->isClass()) {
    const auto& a = static_cast<const sun::types::ClassType&>(*first);
    const auto& b = static_cast<const sun::types::ClassType&>(*second);
    if (a.isPacked() != b.isPacked() || a.getAlignment() != b.getAlignment() ||
        a.getFields().size() != b.getFields().size()) {
      return false;
    }
    for (size_t i = 0; i < a.getFields().size(); ++i) {
      if (!compatibleNativeTypes(a.getFields()[i].type, b.getFields()[i].type,
                                 seen, ignorePointees)) {
        return false;
      }
    }
    return true;
  }
  if (first->isArray()) {
    const auto& a = static_cast<const sun::types::ArrayType&>(*first);
    const auto& b = static_cast<const sun::types::ArrayType&>(*second);
    return a.getDimensions() == b.getDimensions() &&
           compatibleNativeTypes(a.getElementType(), b.getElementType(), seen,
                                 ignorePointees);
  }
  if (first->isFunction()) {
    const auto& a = static_cast<const sun::types::FunctionType&>(*first);
    const auto& b = static_cast<const sun::types::FunctionType&>(*second);
    if (a.canThrow() != b.canThrow() ||
        a.requiresUnsafe() != b.requiresUnsafe() ||
        a.getParamTypes().size() != b.getParamTypes().size() ||
        !compatibleNativeTypes(a.getReturnType(), b.getReturnType(), seen,
                               ignorePointees)) {
      return false;
    }
    for (size_t i = 0; i < a.getParamTypes().size(); ++i) {
      if (!compatibleNativeTypes(a.getParamTypes()[i], b.getParamTypes()[i],
                                 seen, ignorePointees)) {
        return false;
      }
    }
    return true;
  }
  return first->equals(*second);
}

/** Compares a native value with a fresh recursive-type visitation set.
 * @param first Previously declared value type.
 * @param second Newly declared value type.
 * @param ignorePointees Whether ordinary address pointees may differ.
 * @return Whether the value structures agree under the pointer policy. */
static bool compatibleNativeValueTypes(const TypePtr& first,
                                       const TypePtr& second,
                                       bool ignorePointees = false) {
  std::vector<std::pair<const sun::types::Type*, const sun::types::Type*>> seen;
  return compatibleNativeTypes(first, second, seen, ignorePointees);
}

void DeclarationAnalyzer::registerNativeFunction(
    const PrototypeAST& proto, const std::vector<TypePtr>& params,
    TypePtr returnType) {
  auto type = Types::Function(returnType, params);
  auto [entry, inserted] = nativeFunctions_.try_emplace(
      proto.getLinkName(),
      NativeFunctionSignature{type, proto.getName(), proto.getLocation(),
                              proto.isCVariadic()});
  if (inserted) {
    return;
  }
  const auto& previous = entry->second;
  const auto& previousType =
      static_cast<const sun::types::FunctionType&>(*previous.type);
  const auto& previousParams = previousType.getParamTypes();
  std::string differences;
  bool incompatible = false;
  if (previous.variadic != proto.isCVariadic()) {
    differences += "\n  variadic status differs";
    incompatible = true;
  }
  if (previousParams.size() != params.size()) {
    differences +=
        "\n  parameter count: " + std::to_string(previousParams.size()) +
        " versus " + std::to_string(params.size());
    incompatible = true;
  }
  /** Records a differing value type and classifies its pointer contract. */
  auto compare = [&](const std::string& position, const TypePtr& first,
                     const TypePtr& second) {
    if (compatibleNativeValueTypes(first, second)) {
      return;
    }
    differences += "\n  " + position + ": " + first->toDisplayString() +
                   " versus " + second->toDisplayString();
    incompatible |= !compatibleNativeValueTypes(first, second, true);
  };
  compare("return type", previousType.getReturnType(), returnType);
  for (size_t i = 0; i < std::min(previousParams.size(), params.size()); ++i) {
    compare("parameter " + std::to_string(i + 1), previousParams[i], params[i]);
  }
  if (differences.empty()) {
    return;
  }
  std::string message =
      "Conflicting signatures for native symbol '" + proto.getLinkName() +
      "':" + differences + "\n  previous declaration '" + previous.name +
      "' at " + previous.location.toString() + "\n  new declaration '" +
      proto.getName() + "' at " + proto.getLocation().toString();
  if (incompatible) {
    logAndThrowError(
        message +
            "\nNative value types and call signatures must agree; only "
            "ordinary "
            "pointer-pointee differences are permitted with a warning.",
        proto.getLocation());
  }
  sun::support::logWarning(message +
                               "\nPointer representations match, but "
                               "pointed-to types or access contracts differ.",
                           proto.getLocation());
}

void DeclarationAnalyzer::collectDeclarations(
    const std::vector<sun::ast::MoonScopeAST*>& imports) {
  SemanticContext::CollectDeclarationsGuard collection(ctx_);
  passes::forEachImportedBody(imports, ctx_,
                              [this](sun::ast::BlockExprAST& body) {
                                collectDeclarationContracts(body);
                              });
}

}  // namespace sun::semantic_analysis
