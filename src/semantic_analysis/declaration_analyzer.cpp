/** @file Prepares declarations, signatures, dependencies, and variable storage.
 */
#include "semantic_analysis/declaration_analyzer.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ast.h"
#include "ast.pb.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/free_variables.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/lambda_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/prototype_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/type_annotation.h"
#include "ast/using_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/capture.h"
#include "semantic_analysis/constants/constant_value.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declaration_rules.h"
#include "semantic_analysis/declarations/records/alias_declaration_record.h"
#include "semantic_analysis/declarations/records/binding_declaration_record.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/declarations/records/field_declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/interface_declaration_record.h"
#include "semantic_analysis/declarations/records/lambda_declaration_record.h"
#include "semantic_analysis/declarations/records/module_declaration_record.h"
#include "semantic_analysis/declarations/records/parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/typed_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/inference_result.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/passes/import_traversal.h"
#include "semantic_analysis/analysis_session.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/c_abi_types.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "serialization/ast_serializer.h"
#include "support/config.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/pointer_types.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_parameter_type.h"
#include "types/type_utils.h"

/** Prepares declarations, signatures, dependencies, and variable storage. */
namespace sun::semantic_analysis {
using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ClassDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::ast::ModuleAST;
using sun::ast::MoonScopeAST;
using sun::ast::PrototypeAST;
using sun::ast::VariableCreationAST;
using sun::semantic_analysis::CaptureKind;
using sun::semantic_analysis::QualifiedName;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;
using sun::types::ClassType;
using sun::types::TypePtr;
using sun::types::Types;

void DeclarationAnalyzer::analyzeFunctionDefinition(
    sun::ast::FunctionAST& func) {
  if (sema_.hasPrerequisiteBody(func)) {
    return;
  }
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  // Get function signature info (includes qualified name with function
  // context)
  CallableInputs funcInfo = resolveCallableInputs(func);

  if (funcInfo.isForwardDeclaration) {
    const sun::semantic_analysis::CallableSignature signature{
        funcInfo.qualifiedName.baseName, funcInfo.paramTypes};
    const auto definition = ctx_.currentScope().findFunction(ctx_, signature);
    if (definition) {
      const auto definitionInfo = ctx_.readCallable(definition);
      if (!definitionInfo.isForwardDeclaration) {
        if (!definitionInfo.returnType->equals(*funcInfo.returnType) ||
            definitionInfo.canThrow != funcInfo.canThrow) {
          logAndThrowError("Forward declaration does not match its definition",
                           func.getLocation());
        }
        ctx_.expressionFacts().setTarget(func, definition);
      }
    }
  }

  // Templates already have source-name bindings from type registration.
  // Add only concrete callables to the overload index.
  if (!ctx_.analysisSession().isTemplate(proto)) {
    ctx_.currentScope().declareFunction(ctx_, funcInfo.qualifiedName.baseName,
                                        funcInfo.declarationId,
                                        ctx_.currentLocation());
  }

  // Analyze the function body
  if (ctx_.analysisSession().isTemplate(proto)) {
    sema_.analyzeTemplateBody(func);
  } else {
    sema_.analysisResult().beginFunction(func);
    sema_.bodies().analyzeFunction(func);
  }

  // Set the function type on the function node
  ctx_.expressionFacts().setExpressionType(
      func, Types::Function(funcInfo.returnType, funcInfo.paramTypes,
                            funcInfo.canThrow));
  sema_.analysisResult().finishFunction(func);
}

void DeclarationAnalyzer::analyzeModuleDefinition(sun::ast::ModuleAST& nsDecl) {
  // Enter the namespace scope
  ctx_.enterModuleScope(nsDecl.getName());

  for (const auto& expression : nsDecl.getBody().getBody()) {
    analyzeModuleStatement(*expression);
  }

  // Exit the namespace scope
  ctx_.exitScope();
  ctx_.expressionFacts().setExpressionType(nsDecl, Types::Void());
}

void DeclarationAnalyzer::analyzeModuleStatement(ast::ExprAST& expression) {
  if (expression.getType() == sun::ast::ASTNodeType::VARIABLE_CREATION) {
    // Variables retain qualified storage metadata after analysis.
    auto& varCreate = static_cast<sun::ast::VariableCreationAST&>(expression);
    if (expression.isPrecompiled()) {
      // A global imported from a .moon: the storage and its initial
      // value live in the bundle, so there is nothing to analyze — only
      // the type to resolve and the name to register.
      registerImportedVariable(varCreate);
      return;
    }
    // A tracked global registers itself, possibly before the walk gets
    // here; any other variable is registered now.
    const bool tracked = isTrackedGlobal(varCreate);
    sema_.analyzeExpr(expression);
    if (!tracked) {
      setModuleVariableMetadata(varCreate);
    }
  } else {
    sema_.analyzeExpr(expression);
  }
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
  prepareTypeDeclaration(declareExpr);
  ctx_.expressionFacts().setExpressionType(declareExpr, Types::Void());
}

TypePtr DeclarationAnalyzer::prepareTypeDeclaration(
    sun::ast::DeclareTypeAST& declaration) {
  const auto id = ctx_.declarationRegistry().getDeclarationId(declaration);
  ctx_.declarationRegistry().getDeclarationRecord(id);
  const auto& prepared = ctx_.analysisSession().preparedTypeDeclarations;
  if (auto found = prepared.find(id); found != prepared.end()) {
    // Preparation may have run before this builder enabled construction.
    sema_.declarations().prepareBinding(
        ctx_.declarationRegistry().getDeclarationId(declaration),
        found->second);
    sema_.analysisResult().recordTypeDeclaration(declaration, found->second);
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
  AnalysisContext::SourceFileGuard sourceFile(ctx_,
                                            declaration.getSourceFileId());
  AnalysisContext::LocationGuard location(ctx_, declaration.getLocation());
  const auto resolvedType = sema_.typeResolver().typeAnnotationToType(
      declaration.getTypeAnnotation());
  if (declaration.hasAlias()) {
    ctx_.currentScope().registerTypeAliasDeclaration(
        declaration.getAliasName(), id, declaration.getLocation());
    if (!ctx_.analysisSession()
             .getDeclarationConstruction(id)
             .definitionScope) {
      ctx_.registerDeclarationDefinitionScope(id, &ctx_.currentScope());
    }
  }
  ctx_.cacheTypeDeclaration(id, resolvedType);
  sema_.declarations().prepareBinding(
      ctx_.declarationRegistry().getDeclarationId(declaration), resolvedType);
  sema_.analysisResult().recordTypeDeclaration(declaration, resolvedType);
  return resolvedType;
}

TypePtr DeclarationAnalyzer::resolveTypeAlias(const std::string& name) {
  for (auto* scope = &ctx_.currentScope(); scope; scope = scope->parent) {
    const auto id = scope->findTypeAliasDeclaration(name);
    if (!id) {
      continue;
    }
    const auto prepared =
        ctx_.analysisSession().preparedTypeDeclarations.find(id);
    if (prepared != ctx_.analysisSession().preparedTypeDeclarations.end()) {
      return prepared->second;
    }
    AnalysisContext::DeclarationScopeGuard definitionScope(ctx_, id);
    resolvePendingDeclaration(id);
    auto* syntax = const_cast<sun::ast::DeclareTypeAST*>(
        ctx_.analysisSession().getDeclarationSyntax<sun::ast::DeclareTypeAST>(
            id));
    if (!syntax) {
      logAndThrowError("Unprepared type alias has no declaration syntax");
    }
    return prepareTypeDeclaration(*syntax);
  }
  return nullptr;
}

void DeclarationAnalyzer::collectDeclarations(BlockExprAST& block) {
  // Only hoist at module level (not inside function bodies where captures
  // and local variable ordering matter)
  if (!ctx_.isAtModuleLevel()) {
    return;
  }

  AnalysisContext::CollectDeclarationsGuard collection(ctx_);
  collectDeclarationContracts(block);
}

void DeclarationAnalyzer::bindUsingStatements(BlockExprAST& block) {
  // Bind this block's using statements before anything in it is resolved.
  // Module-level using statements apply throughout their file or module environment.
  // Bind them before checking contracts, regardless of their written position.
  // Type registration already created every module scope.
  for (const auto& expr : block.getBody()) {
    AnalysisContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    if (expr->getType() == ASTNodeType::USING) {
      registerUsing(static_cast<sun::ast::UsingAST&>(*expr));
    }
  }

  // Bind parent using statements before visiting child modules.
  for (const auto& expr : block.getBody()) {
    AnalysisContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    switch (expr->getType()) {
      case ASTNodeType::SOURCE_FILE:
        bindUsingStatements(static_cast<BlockExprAST&>(*expr));
        break;
      case ASTNodeType::MODULE: {
        auto& nsDecl = static_cast<ModuleAST&>(*expr);
        ctx_.enterModuleScope(nsDecl.getName());
        bindUsingStatements(const_cast<BlockExprAST&>(nsDecl.getBody()));
        break;
      }
      case ASTNodeType::MOON_SCOPE: {
        // The bundle being built: its sources are collected here, in
        // declaration order with everything else, under the bundle's hash.
        // Imported bundles were completed by Moon-library importing.
        auto& moonScope = static_cast<MoonScopeAST&>(*expr);
        if (!moonScope.isOwnBundle()) {
          break;
        }
        ctx_.enterModuleScope(moonScope.getContentHash());
        bindUsingStatements(const_cast<BlockExprAST&>(moonScope.getBody()));
        break;
      }
      default:
        break;
    }
  }
}

void DeclarationAnalyzer::mergePartialClasses(BlockExprAST& block) {
  for (const auto& expr : block.getBody()) {
    AnalysisContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    switch (expr->getType()) {
      case ASTNodeType::SOURCE_FILE:
        mergePartialClasses(static_cast<BlockExprAST&>(*expr));
        break;
      case ASTNodeType::CLASS_DEFINITION: {
        sema_.classes().mergeSourcePartialClass(
            static_cast<ClassDefinitionAST&>(*expr));
        break;
      }
      case ASTNodeType::MODULE: {
        auto& nsDecl = static_cast<ModuleAST&>(*expr);
        ctx_.enterModuleScope(nsDecl.getName());
        mergePartialClasses(const_cast<BlockExprAST&>(nsDecl.getBody()));
        break;
      }
      case ASTNodeType::MOON_SCOPE: {
        // The bundle being built: its sources are collected here, in
        // declaration order with everything else, under the bundle's hash.
        // Imported bundles were completed by Moon-library importing.
        auto& moonScope = static_cast<MoonScopeAST&>(*expr);
        if (!moonScope.isOwnBundle()) {
          break;
        }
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
        prepareDeclarationFunctions(definition);
        sema_.declarations().prepareDeclaration(definition);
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
    AnalysisContext::SourceFileGuard sourceFile(ctx_,
                                              expression->getSourceFileId());
    if (expression->getType() == ASTNodeType::SOURCE_FILE) {
      collectDeclarationContracts(static_cast<BlockExprAST&>(*expression));
    } else if (auto* declaration =
                   dynamic_cast<sun::ast::DeclareTypeAST*>(expression.get())) {
      tryResolveDeclarationContract(*declaration);
    } else if (auto* module = dynamic_cast<ModuleAST*>(expression.get())) {
      prepareDeclarationFunctions(*module);
      sema_.declarations().prepareDeclaration(*module);
      ctx_.enterModuleScope(module->getName());
      collectDeclarationContracts(const_cast<BlockExprAST&>(module->getBody()));
    } else if (auto* moon = dynamic_cast<MoonScopeAST*>(expression.get());
               moon && moon->isOwnBundle()) {
      prepareDeclarationFunctions(*moon);
      sema_.declarations().prepareDeclaration(*moon);
      ctx_.enterModuleScope(moon->getContentHash());
      collectDeclarationContracts(const_cast<BlockExprAST&>(moon->getBody()));
    }
  }

  // Resolve every concrete interface, including interfaces no other declaration
  // references. Interfaces with value-dependent members join the pending queue.
  for (const auto& expression : block.getBody()) {
    AnalysisContext::SourceFileGuard sourceFile(ctx_,
                                              expression->getSourceFileId());
    if (const auto* definition =
            dynamic_cast<const ast::InterfaceDefinitionAST*>(
                expression.get())) {
      if (definition->isGeneric()) {
        prepareDeclarationFunctions(*definition);
        sema_.declarations().prepareDeclaration(*definition);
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
    AnalysisContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    if (expr->getType() != ASTNodeType::CLASS_DEFINITION) {
      continue;
    }
    auto& classDef = static_cast<ClassDefinitionAST&>(*expr);
    if (classDef.isPartial()) {
      continue;
    }
    if (classDef.isGeneric()) {
      prepareDeclarationFunctions(classDef);
      sema_.declarations().prepareDeclaration(classDef);
      continue;
    }
    if (ctx_.analysisSession().isClassShapePrepared(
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
    AnalysisContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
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
  AnalysisContext::SourceFileGuard sourceFile(ctx_, func.getSourceFileId());
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  // Skip lambdas and anonymous functions
  if (proto.getName().empty()) {
    return;
  }

  checkSignatureLifetimes(proto, func.getLocation());

  // Generic and parameter-pack templates were registered before resolution.
  if (ctx_.analysisSession().isTemplate(proto)) {
    const auto id = ctx_.declarationRegistry().getDeclarationId(func);
    prepareFunctionDeclaration(id);
    sema_.analysisResult().selectDeclaration(id);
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

  const auto& qualifiedName = ctx_.declarationNames().name(proto);

  const auto declaration = ctx_.declarationRegistry().getDeclarationId(func);
  ctx_.setCallableParamTypes(declaration, std::move(paramTypes));
  ctx_.setCallableReturnType(declaration, returnType);
  prepareFunctionDeclaration(declaration);
  sema_.analysisResult().selectDeclaration(declaration);
  ctx_.currentScope().declareFunction(ctx_, qualifiedName.baseName, declaration,
                                      ctx_.currentLocation());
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
  const auto [previous, inserted] = ctx_.retainNativeFunction(
      proto.getLinkName(),
      NativeFunctionSignature{type, proto.getName(), proto.getLocation(),
                              proto.isCVariadic()});
  if (inserted) {
    return;
  }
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
  AnalysisContext::CollectDeclarationsGuard collection(ctx_);
  passes::forEachImportedBody(imports, ctx_,
                              [this](sun::ast::BlockExprAST& body) {
                                collectDeclarationContracts(body);
                              });
}

bool DeclarationAnalyzer::tryAnalyzeDeclaration(ExprAST& expr) {
  if (!ctx_.isAtModuleLevel()) {
    if (const auto id = ctx_.declarationRegistry().getDeclarationId(expr)) {
      ctx_.registerDeclarationDefinitionScope(id, &ctx_.currentScope());
    }
  }
  switch (expr.getType()) {
    case ASTNodeType::VARIABLE_CREATION:
      analyzeVariableCreation(
          static_cast<sun::ast::VariableCreationAST&>(expr));
      break;

    case ASTNodeType::REFERENCE_CREATION:
      analyzeReferenceCreation(
          static_cast<sun::ast::ReferenceCreationAST&>(expr));
      break;

    case ASTNodeType::FUNCTION: {
      auto& function = static_cast<FunctionAST&>(expr);
      analyzeFunctionDefinition(function);
      break;
    }

    case ASTNodeType::SOURCE_FILE:
      for (const auto& statement : static_cast<BlockExprAST&>(expr).getBody()) {
        sema_.analyzeExpr(*statement);
      }
      ctx_.expressionFacts().setExpressionType(expr, Types::Void());
      break;

    case ASTNodeType::MODULE:
      analyzeModuleDefinition(static_cast<sun::ast::ModuleAST&>(expr));
      break;

    case ASTNodeType::MOON_SCOPE:
      analyzeMoonScope(expr);
      break;

    case ASTNodeType::USING: {
      registerUsing(static_cast<sun::ast::UsingAST&>(expr));
      ctx_.expressionFacts().setExpressionType(expr, Types::Void());
      break;
    }

    case ASTNodeType::CLASS_DEFINITION:
      sema_.classes().analyzeClassDefinition(
          static_cast<sun::ast::ClassDefinitionAST&>(expr));
      break;

    case ASTNodeType::INTERFACE_DEFINITION:
      sema_.interfaces().analyzeInterfaceDefinition(
          static_cast<sun::ast::InterfaceDefinitionAST&>(expr));
      break;

    case ASTNodeType::ENUM_DEFINITION: {
      sema_.enums().analyzeEnumDefinition(
          static_cast<sun::ast::EnumDefinitionAST&>(expr));
      break;
    }

    case ASTNodeType::DECLARE_TYPE:
      analyzeDeclareType(static_cast<sun::ast::DeclareTypeAST&>(expr));
      break;

    default:
      return false;
  }
  return true;
}

void DeclarationAnalyzer::enterDependencyParameterScope(
    const ast::SourceDeclaration& declaration,
    const std::vector<ast::TypeParameter>& parameters) {
  if (parameters.empty()) {
    return;
  }
  auto& registry = ctx_.declarationRegistry();
  const auto& identity = registry.getSourceDeclaration(declaration);
  std::vector<sun::types::TypePtr> bindings;
  for (size_t index = 0; index < parameters.size(); ++index) {
    bindings.push_back(makeTypeParameter(
        parameters[index], registry, identity.getTypeParameters().at(index)));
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
          {&dimension, &ctx_.currentScope(), ctx_.currentSourceFileId()});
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
  const auto declaration = ctx_.currentScope().lookupTypeDeclaration(
      ctx_, annotation.baseName, ctx_.analysisSession());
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
      AnalysisContext::ScopeSwitchGuard scope(ctx_, declaration->definitionScope);
      AnalysisContext::SourceFileGuard file(ctx_, enumeration.getSourceFileId());
      collectConstantDependencies(enumeration, visitedDeclarations,
                                  dependencies);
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
    if (!ctx_.analysisSession().isTemplate(function->getProto())) {
      collectConstantDependencies(*function, visitedDeclarations, dependencies);
    }
  } else if (const auto* interface =
                 dynamic_cast<const ast::InterfaceDefinitionAST*>(
                     &declaration)) {
    AnalysisContext::ScopeSwitchGuard parameterScope(ctx_, &ctx_.currentScope());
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
    AnalysisContext::ScopeSwitchGuard parameterScope(ctx_, &ctx_.currentScope());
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
  AnalysisContext::SourceFileGuard file(ctx_, function.getSourceFileId());
  const auto& prototype = function.getProto();
  AnalysisContext::ScopeSwitchGuard parameterScope(ctx_, &ctx_.currentScope());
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
  AnalysisContext::ScopeSwitchGuard parameterScope(ctx_, &ctx_.currentScope());
  enterDependencyParameterScope(enumeration.sourceDeclaration(),
                                enumeration.getTypeParameters());
  for (const auto& variant : enumeration.getVariants()) {
    for (const auto& payload : variant.payloadTypes) {
      collectConstantDependencies(payload, visitedDeclarations, dependencies);
    }
  }
}

void DeclarationAnalyzer::collectConstantDependenciesInDefinitionScope(
    const ast::ExprAST& declaration, LexicalScope* definitionScope,
    std::set<const ast::ExprAST*>& visitedDeclarations,
    std::vector<ConstantDependency>& dependencies) {
  AnalysisContext::ScopeSwitchGuard scope(ctx_, definitionScope);
  AnalysisContext::SourceFileGuard file(ctx_, declaration.getSourceFileId());
  collectConstantDependencies(declaration, visitedDeclarations, dependencies);
}

std::vector<DeclarationAnalyzer::ConstantDependency>
DeclarationAnalyzer::getConstantDependencies(const ast::ExprAST& declaration) {
  // Imported contracts already carry concrete dimensions. Source collection,
  // including direct pass callers, records unresolved contracts without bodies.
  if (sema_.phase() == SemanticAnalysisPhase::ImportMoonLibraries ||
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
  if (sema_.phase() == SemanticAnalysisPhase::ImportMoonLibraries ||
      declaration.isPrecompiled()) {
    return false;
  }
  const auto* variable =
      dynamic_cast<const ast::VariableCreationAST*>(&declaration);
  return variable && !variable->hasTypeAnnotation();
}

void DeclarationAnalyzer::deferDeclaration(
    ast::ExprAST& declaration, std::vector<ConstantDependency> dependencies) {
  const auto id = ctx_.declarationRegistry().getDeclarationId(declaration);
  if (pendingDeclarations_.emplace(id, std::move(dependencies)).second) {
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

void DeclarationAnalyzer::resolvePendingDeclaration(DeclarationId id) {
  auto& registry = ctx_.declarationRegistry();
  rethrowDeclarationFailure(id);
  const auto found = pendingDeclarations_.find(id);
  if (found == pendingDeclarations_.end()) {
    return;
  }
  const auto* syntax = ctx_.analysisSession().getDeclarationSyntax(id);
  if (!syntax) {
    support::logAndThrowError("Pending declaration has no registered syntax");
  }
  auto& declaration = const_cast<ast::ExprAST&>(*syntax);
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
  /** Remove finished work and restore the dependency chain on either outcome.
   */
  auto finishResolution = llvm::make_scope_exit([&] {
    pendingDeclarations_.erase(id);
    resolvingDeclarations_.pop_back();
  });
  AnalysisContext::DeclarationScopeGuard scope(ctx_, id);
  AnalysisContext::LocationGuard location(ctx_, declaration.getLocation());
  try {
    for (const auto& dependency : found->second) {
      AnalysisContext::ScopeSwitchGuard definitionScope(ctx_, dependency.scope);
      AnalysisContext::SourceFileGuard definitionFile(ctx_,
                                                    dependency.sourceFile);
      sema_.typeResolver().resolveArrayDimension(*dependency.dimension);
    }
    resolveDeclarationContract(declaration);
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
    auto consume =
        llvm::make_scope_exit([&] { pendingDeclarationQueue_.pop_front(); });
    resolvePendingDeclaration(id);
  }
}

void DeclarationAnalyzer::requireFunctionSignatures(const std::string& name) {
  if (sema_.phase() != SemanticAnalysisPhase::EvaluateConstants) {
    return;
  }
  /** Complete the pending overloads owned by a particular lookup scope. */
  auto completeInScope = [&](LexicalScope* scope, const std::string& baseName) {
    bool found = false;
    for (size_t index = 0; index < pendingDeclarationQueue_.size(); ++index) {
      const auto id = pendingDeclarationQueue_[index];
      const auto task = pendingDeclarations_.find(id);
      if (task == pendingDeclarations_.end()) {
        continue;
      }
      const auto* function =
          ctx_.analysisSession().getDeclarationSyntax<ast::FunctionAST>(id);
      if (function && function->getProto().getName() == baseName &&
          ctx_.analysisSession().getDeclarationDefinitionScope(id) == scope) {
        resolvePendingDeclaration(id);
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
  for (auto* scope = &ctx_.currentScope(); scope;
       scope = scope->lookupParent()) {
    if (scope->findVariable(name)) {
      return;
    }
    if (completeInScope(scope, name) || !scope->findFunctions(name).empty()) {
      return;
    }
    bool imported = false;
    for (const auto& binding : scope->getUsingBindings()) {
      if (binding.sourceScope &&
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
      !ctx_.analysisSession().getGlobalInitializer(varCreate)) {
    if (auto value = constants::adoptType(*varCreate.getImportedConstant(),
                                          sun::types::unwrapRef(type))) {
      constants::GlobalInitRecord record;
      record.kind = constants::GlobalInitKind::Image;
      record.isConst = true;
      record.value = std::move(*value);
      ctx_.cacheGlobalInitializer(varCreate, std::move(record));
    }
  }

  // Prepare lookup metadata directly because imported globals have no body.
  const auto declarationId =
      ctx_.declarationRegistry().getDeclarationId(varCreate);
  const auto& qualifiedName = ctx_.declarationNames().name(varCreate);
  ctx_.currentScope().declareImportedVariable(
      ctx_, varCreate.getName(),
      VariableInfo{.type = type,
                   .isGlobal = true,
                   .isFunctionParam = false,
                   .isConst = varCreate.isConst(),
                   .qualifiedName = qualifiedName,
                   .visibility = varCreate.getVisibility(),
                   .isCExtern = varCreate.isCExtern(),
                   .declarationId = declarationId});

  sema_.declarations().prepareVariableDeclaration(varCreate, type);
  sema_.analysisResult().recordVariable(varCreate, type);
}

void DeclarationAnalyzer::registerUsing(sun::ast::UsingAST& usingDecl) {
  // "using A.B;" where A.B is a module name means "import all from A.B"
  std::string namespacePath = usingDecl.getNamespacePathString();
  std::string target = usingDecl.getTarget();
  if (usingDecl.getModuleDeclaration()) {
    auto id = ctx_.analysisSession()
                  .declarationRegistry.findDeclarationByPersistentId(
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
      UsingStatementInfo statement(displayPath, "*");
      ctx_.addUsingStatement(statement);
      ctx_.addUsingBinding(UsingBinding::wildcard(modScope));
      return;
    }
  }

  // Bind a selected symbol or all names from the namespace
  UsingStatementInfo statement(namespacePath, target);
  ctx_.addUsingStatement(statement);
  if (auto* modScope = ctx_.lookupModuleScope(namespacePath)) {
    ctx_.requireModuleAccessible(*modScope, usingDecl.getLocation());
    if (statement.isWildcard) {
      ctx_.addUsingBinding(UsingBinding::wildcard(modScope));
    } else {
      ctx_.addUsingBinding(UsingBinding(target, modScope, target));
    }
  }
}

// -------------------------------------------------------------------
// Signature validation
// -------------------------------------------------------------------

std::vector<TypePtr> DeclarationAnalyzer::validateAndResolveParamTypes(
    PrototypeAST& proto, std::optional<SourceLocation> loc,
    bool allowByValueObjects) {
  // Validate parameter names
  for (const auto& argName : proto.getArgNames()) {
    validateNotReserved(argName, "Parameter name", loc);
  }

  // Resolve parameter types
  std::vector<TypePtr> paramTypes;
  for (auto& [argName, argType] : proto.getMutableArgs()) {
    TypePtr paramType = sema_.typeResolver().typeAnnotationToType(argType);

    /**
     * Check for compound types being passed by value
     */
    if constexpr (sun::support::Config::REQUIRE_REF_FOR_COMPOUND_PARAMS) {
      // C externs are exempt: passing a struct by value is what the C ABI
      // specifies, so it is the callee's signature rather than a Sun choice.
      if (!allowByValueObjects && paramType && paramType->isCompound()) {
        // Error: compound types must be passed by reference
        logAndThrowError("Parameter '" + argName + "' has compound type '" +
                             paramType->toDisplayString() +
                             "' which cannot be passed by value. Use 'ref " +
                             paramType->toDisplayString() + "' instead.",
                         loc);
      }
    }
    // When REQUIRE_REF_FOR_COMPOUND_PARAMS is false, compound types are
    // passed by value with move semantics - no ref wrapping needed.

    paramTypes.push_back(paramType);
  }

  return paramTypes;
}

CallableInputs DeclarationAnalyzer::resolveCallableInputs(FunctionAST& func) {
  const auto declaration = ctx_.declarationRegistry().getDeclarationId(func);
  AnalysisContext::DeclarationScopeGuard definitionScope(ctx_, declaration);
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());
  checkSignatureLifetimes(proto, func.getLocation());
  AnalysisContext::ScopeSwitchGuard parameters(
      ctx_, ctx_.analysisSession().getDeclarationParameterScope(declaration));

  // Only declared generic parameters may remain unresolved in a signature.
  if (!proto.getTypeParameters().empty()) {
    std::vector<TypePtr> parameters;
    for (size_t i = 0; i < proto.getTypeParameters().size(); ++i) {
      parameters.push_back(sun::semantic_analysis::makeTypeParameter(
          proto.getTypeParameters()[i], ctx_.declarationRegistry(),
          ctx_.declarationRegistry()
              .getSourceDeclaration(proto)
              .getTypeParameters()
              .at(i)));
    }
    ctx_.enterTypeParamScope(proto.getTypeParameterNames(), parameters);
  }

  // Validate function name (if named function, not lambda)
  if (!proto.getName().empty()) {
    validateNotReserved(proto.getName(), "Function name", func.getLocation());
  }

  std::vector<sun::semantic_analysis::Capture> captures;

  // Validate and resolve parameter types. Only C externs may take objects by
  // value; see validateAndResolveParamTypes.
  std::vector<TypePtr> paramTypes = validateAndResolveParamTypes(
      proto, func.getLocation(), /*allowByValueObjects=*/func.isCExtern());

  // Resolve return type if specified; Void for constructors (no return type)
  TypePtr returnType = Types::Void();
  if (proto.hasReturnType()) {
    returnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
    if (!returnType) {
      logAndThrowError("Failed to resolve return type for function '" +
                           proto.getName() + "'",
                       func.getLocation());
    }
  }

  assert(ctx_.declarationNames().hasName(proto) &&
         "Function declaration must be named first");
  const auto& qualifiedName = ctx_.declarationNames().name(proto);

  CallableInputs info;
  info.returnType = returnType;
  info.paramTypes = std::move(paramTypes);
  info.captures = std::move(captures);
  info.qualifiedName = qualifiedName;
  info.declarationId = declaration;
  info.canThrow = proto.canThrow();
  info.isCVariadic = proto.isCVariadic();
  info.isCExtern = func.isCExtern();
  info.isForwardDeclaration =
      func.isExtern() && !func.isCExtern() && !func.isPrecompiled();
  info.visibility = func.getVisibility();
  ctx_.setCallableCaptures(declaration, info.captures);
  ctx_.setCallableParamTypes(declaration, info.paramTypes);
  ctx_.setCallableReturnType(declaration, info.returnType);
  return info;
}

void DeclarationAnalyzer::checkAnnotationLifetimes(
    const sun::ast::TypeAnnotation& annot, const SourceLocation& location) {
  auto checkName = [&](const std::string& name) {
    if (name == "_") {
      return;
    }
    if (name == "this") {
      if (!ctx_.currentScope().findLifetime("this")) {
        logAndThrowError(
            "the 'this lifetime is only usable inside class and interface "
            "members - it names the receiver's lifetime",
            location);
      }
      return;
    }
    if (!ctx_.currentScope().findLifetime(name)) {
      logAndThrowError("use of undeclared lifetime '" + name +
                           ". Declare it on a function (function f<'" + name +
                           ">) or lambda literal (<'" + name +
                           ">(...) => ...), or on the class (class C<'" + name +
                           ">)",
                       location);
    }
  };
  if (!annot.lifetimeName.empty()) {
    checkName(annot.lifetimeName);
  }
  for (const auto& name : annot.lifetimeArguments) {
    checkName(name);
  }
  if (annot.elementType) {
    checkAnnotationLifetimes(*annot.elementType, location);
  }
  for (const auto& param : annot.paramTypes) {
    checkAnnotationLifetimes(*param, location);
  }
  if (annot.returnType) {
    checkAnnotationLifetimes(*annot.returnType, location);
  }
  for (const auto& typeArg : annot.typeArguments) {
    checkAnnotationLifetimes(*typeArg, location);
  }
}

void DeclarationAnalyzer::checkSignatureLifetimes(
    const PrototypeAST& proto, const SourceLocation& location) {
  rejectDuplicateLifetimes(proto.getLifetimeParameters(), "");
  const auto declaration = ctx_.declarationRegistry().getDeclarationId(proto);
  AnalysisContext::DeclarationScopeGuard definition(ctx_, declaration);
  for (const auto& lp : proto.getLifetimeParameters()) {
    if (ctx_.currentScope().findLifetime(lp.name)) {
      logAndThrowError("lifetime '" + lp.name +
                           " is already declared by an enclosing declaration",
                       lp.span);
    }
  }
  AnalysisContext::ScopeSwitchGuard parameters(
      ctx_, ctx_.prepareDeclarationParameterScope(declaration));
  for (const auto& [argName, argType] : proto.getArgs()) {
    checkAnnotationLifetimes(argType, location);
  }
  if (proto.hasReturnType()) {
    checkAnnotationLifetimes(*proto.getReturnType(), location);
  }
}

CallableInputs DeclarationAnalyzer::resolveLambdaInputs(
    sun::ast::LambdaAST& lambda) {
  PrototypeAST& proto = const_cast<PrototypeAST&>(lambda.getProto());

  // Build captures using current scope information
  std::vector<sun::semantic_analysis::Capture> captures = buildCaptures(lambda);

  // Validate and resolve parameter types
  std::vector<TypePtr> paramTypes = validateAndResolveParamTypes(proto);

  // Resolve return type (Sun requires return type annotations on lambdas,
  // parser enforces this, but check defensively)
  TypePtr returnType = Types::Void();
  if (proto.hasReturnType()) {
    returnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
    if (!returnType) {
      logAndThrowError("Failed to resolve return type for lambda",
                       lambda.getLocation());
    }
  }

  const auto declaration = ctx_.declarationRegistry().getDeclarationId(proto);
  ctx_.setCallableCaptures(declaration, captures);
  ctx_.setCallableParamTypes(declaration, paramTypes);
  ctx_.setCallableReturnType(declaration, returnType);
  return {returnType, paramTypes, captures};
}

void DeclarationAnalyzer::validateTypeParameter(const TypePtr& type,
                                                const ExprAST& node) {
  if (!type || !type->isTypeParameter()) {
    return;
  }

  auto* typeParam =
      static_cast<const sun::types::TypeParameterType*>(type.get());

  // Type traits (_Integer, _Float, etc.) are not scope-bound type parameters
  if (sun::semantic_analysis::type_analysis::isTypeTrait(
          typeParam->getName())) {
    return;
  }

  TypePtr found = ctx_.findTypeParameter(typeParam->getName());
  if (!found) {
    const SourceLocation& loc = node.getLocation();
    std::string msg = "Unknown type parameter '" + typeParam->getName() +
                      "' at " + std::to_string(loc.line) + ":" +
                      std::to_string(loc.column) + " in '" + node.toString() +
                      "'. This is a bug in the compiler - please report it.";
    logAndThrowError(msg, loc);
  }
}

std::vector<sun::semantic_analysis::Capture> DeclarationAnalyzer::buildCaptures(
    const sun::ast::LambdaAST& lambda) {
  const sun::ast::PrototypeAST& proto = lambda.getProto();

  // A lambda body compiles as its own function and cannot reach the
  // enclosing method's receiver, and `this` cannot be named in a capture
  // list: the receiver is a borrow of the whole object. To run a method on
  // a thread or a callback, bind it as a value (`this.poll`) instead.
  for (const auto& stmt : lambda.getBody().getBody()) {
    const ExprAST* thisUse = stmt ? findThisUse(*stmt) : nullptr;
    if (thisUse) {
      logAndThrowError(
          "A lambda cannot use 'this'. Read the fields it needs into local "
          "variables and capture those, pass them as arguments, or use a "
          "bound method ('this.method') as the callable instead",
          thisUse->getLocation());
    }
  }

  // Collect bound variables (lambda parameters)
  std::set<std::string> boundVars;
  for (const auto& arg : proto.getArgNames()) {
    boundVars.insert(arg);
  }

  std::set<std::string> freeVars =
      sun::ast::collectFreeVariablesInBlock(lambda.getBody(), boundVars);

  const auto& refNames = proto.getRefCaptureNames();
  auto isDeclaredRef = [&](const std::string& name) {
    return std::find(refNames.begin(), refNames.end(), name) != refNames.end();
  };
  const auto& ownedNames = proto.getOwnedCaptureNames();

  // Every name in the capture list must be a variable the body actually uses
  auto checkListedName = [&](const std::string& name,
                             bool byRef) -> const VariableInfo* {
    if (!freeVars.count(name)) {
      logAndThrowError("Capture list names '" + name +
                           "' but the lambda body does not use it",
                       lambda.getLocation());
    }
    const VariableInfo* varInfo = ctx_.lookupVariable(name);
    if (!varInfo || !varInfo->type) {
      logAndThrowError("Unknown variable '" + name + "' in lambda capture list",
                       lambda.getLocation());
    }
    if (varInfo->isGlobal) {
      logAndThrowError(
          "Cannot capture global variable '" + name +
              (byRef ? "' by reference; globals are accessed directly"
                     : "'; globals are accessed directly"),
          lambda.getLocation());
    }
    // Capturing a name the enclosing lambda holds by value would reach into
    // that closure's own storage — as a borrow it would alias it, and as an
    // owned capture it would take it away.
    if (varInfo->captureKind && *varInfo->captureKind != CaptureKind::Borrow) {
      logAndThrowError("Cannot capture '" + name +
                           (byRef ? "' by reference" : "'") +
                           ": the enclosing lambda captures it by value",
                       lambda.getLocation());
    }
    return varInfo;
  };

  for (const auto& refName : refNames) {
    checkListedName(refName, /*byRef=*/true);
  }
  for (const auto& ownedName : ownedNames) {
    if (isDeclaredRef(ownedName)) {
      logAndThrowError("Capture list names '" + ownedName +
                           "' twice; a capture is either borrowed or owned",
                       lambda.getLocation());
    }
    checkListedName(ownedName, /*byRef=*/false);
  }

  std::vector<sun::semantic_analysis::Capture> captures;
  for (const auto& var : freeVars) {
    // Look up the variable's type
    const VariableInfo* varInfo = ctx_.lookupVariable(var);
    if (varInfo && varInfo->type) {
      if (varInfo->isGlobal) {
        continue;  // Skip global variables - they don't need to be captured
      }
      CaptureKind kind = isDeclaredRef(var)          ? CaptureKind::Borrow
                         : proto.isOwnedCapture(var) ? CaptureKind::Owned
                                                     : CaptureKind::ByValue;
      // A compound value cannot be picked up implicitly — the env copy would
      // silently break aliasing. Naming it in the capture list says which of
      // the three things you meant.
      if (kind == CaptureKind::ByValue &&
          sun::types::unwrapRef(varInfo->type)->isCompound()) {
        logAndThrowError("Cannot capture '" + var + "' of compound type '" +
                             varInfo->type->toDisplayString() +
                             "' by value; capture it by reference with '[ref " +
                             var + "]() => ...', read it with '[const ref " +
                             var +
                             "]() => ...', or move it into the lambda with '[" +
                             var + "]() => ...'",
                         lambda.getLocation());
      }
      // An owned capture of a borrow would launder the borrow into a value
      if (kind == CaptureKind::Owned && varInfo->type->isReference()) {
        logAndThrowError(
            "Cannot move '" + var +
                "' into the lambda: it is a reference, so the value belongs to "
                "someone else. Capture it with '[ref " +
                var + "]() => ...' or '[const ref " + var + "]() => ...'",
            lambda.getLocation());
      }
      // A constant stays constant inside the lambda, however it is captured;
      // `[const ref x]` makes an otherwise mutable variable read-only there.
      // An owned capture is the closure's own value, so it is mutable there
      // even when the variable it came from was constant.
      bool isConst =
          kind != CaptureKind::Owned &&
          ((kind == CaptureKind::Borrow && proto.isConstRefCapture(var)) ||
           varInfo->isConst || sun::types::isConstRef(varInfo->type));
      captures.push_back(
          {var, varInfo->type, kind, isConst, varInfo->declarationId});
    }
  }

  return captures;
}

using sun::semantic_analysis::containsCall;
using sun::semantic_analysis::isBorrowableLvalue;
using sun::types::isAssignableTo;
using sun::types::unwrapRef;

void DeclarationAnalyzer::analyzeVariableCreation(
    sun::ast::VariableCreationAST& varCreate) {
  if (isTrackedGlobal(varCreate)) {
    // An earlier use may already have analyzed this global, which gave it
    // its type
    if (!ctx_.expressionFacts().get(varCreate)) {
      analyzeGlobal(varCreate, ctx_.currentScope());
    }
    return;
  }
  analyzeVariableDeclaration(varCreate);
}

bool DeclarationAnalyzer::isTrackedGlobal(
    const sun::ast::VariableCreationAST& varCreate) {
  return ctx_.isAtModuleLevel() && ctx_.declarationNames().hasName(varCreate) &&
         ctx_.declarationRegistry().getDeclarationId(varCreate) &&
         ctx_.declarationRegistry().findGlobal(
             ctx_.declarationNames().name(varCreate)) ==
             ctx_.declarationRegistry().getDeclarationId(varCreate);
}

void DeclarationAnalyzer::verifyGlobalVarIsNotRepeated(
    const sun::ast::VariableCreationAST& global) const {
  auto repeated =
      std::find(globalsInProgress_.begin(), globalsInProgress_.end(), &global);
  if (repeated == globalsInProgress_.end()) {
    return;
  }
  const std::string& name = global.getName();
  std::string cycle;
  for (auto step = repeated; step != globalsInProgress_.end(); ++step) {
    cycle += (*step)->getName() + " -> ";
  }
  logAndThrowError(
      "Global variable '" + name + "' depends on itself: " + cycle + name,
      global.getLocation());
}

void DeclarationAnalyzer::analyzeGlobal(sun::ast::VariableCreationAST& global,
                                        LexicalScope& scope) {
  const auto id = ctx_.declarationRegistry().getDeclarationId(global);
  if (ctx_.declarationRegistry().getDeclarationState(id) ==
      DeclarationState::Pending) {
    resolvePendingDeclaration(id);
    if (ctx_.expressionFacts().get(global)) {
      return;
    }
  }
  const std::string& name = global.getName();
  verifyGlobalVarIsNotRepeated(global);

  // A class field or a function signature asks for its array sizes while
  // declarations are still being collected, when no function can be called
  // yet: functions are registered after the types their signatures mention.
  if (ctx_.isCollectingDeclarations() && global.getValue()) {
    if (containsCall(*global.getValue())) {
      logAndThrowError(
          "'" + name +
              "' is needed by a class field or a function signature, so its "
              "value cannot come from calling a function; write the value "
              "out, or compute it from other constants",
          global.getLocation());
    }
  }

  // The initializer belongs to the scope and file of the declaration, and to
  // no class or function, wherever the use that asked for it happens to be.
  AnalysisContext::ScopeSwitchGuard scopeSwitch(ctx_, &scope);
  AnalysisContext::SourceFileGuard sourceFile(ctx_, global.getSourceFileId());
  auto savedClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(nullptr);
  globalsInProgress_.push_back(&global);

  /** Puts back the analysis state of the code that used the global. */
  struct Restore {
    DeclarationAnalyzer& sema;
    std::shared_ptr<sun::types::ClassType> currentClass;

    /** Restores the saved state, including when an error unwinds. */
    ~Restore() {
      sema.ctx_.setCurrentClass(currentClass);
      sema.globalsInProgress_.pop_back();
    }
  } restore{*this, std::move(savedClass)};

  analyzeVariableDeclaration(global);
  // Inside a module it is also reachable as `module.name`. A bundle's hash
  // scope is not a module the program can name.
  const auto& namespaceScope = ctx_.currentScope();
  if (namespaceScope.getType() == ScopeType::Module &&
      !isLibraryScope(namespaceScope.scopeName)) {
    setModuleVariableMetadata(global);
  }
}

void DeclarationAnalyzer::setModuleVariableMetadata(
    const sun::ast::VariableCreationAST& variable) {
  ctx_.currentScope().setModuleVariableMetadata(
      ctx_.declarationNames().name(variable), variable.getVisibility(),
      variable.isCExtern(),
      ctx_.declarationRegistry().getDeclarationId(variable));
}

void DeclarationAnalyzer::ensureGlobalAnalyzed(const std::string& name) {
  if (UnanalyzedGlobal global = ctx_.currentScope().findUnanalyzedGlobal(
          name, ctx_.analysisSession(), ctx_.expressionFacts())) {
    analyzeGlobal(*global.node, *global.scope);
  }
}

void DeclarationAnalyzer::ensureModuleGlobalAnalyzed(
    const std::string& modulePath, const std::string& name) {
  auto* moduleScope = ctx_.lookupModuleScope(modulePath);
  if (!moduleScope) {
    return;
  }
  const auto& declarations = ctx_.declarationRegistry();
  const auto* global = findVariableNode(
      ctx_.analysisSession(),
      declarations.findGlobal(QualifiedName(moduleScope->scopePath, name)));
  if (global && !ctx_.expressionFacts().get(*(global))) {
    analyzeGlobal(const_cast<sun::ast::VariableCreationAST&>(*global),
                  *ctx_.analysisSession().getDeclarationDefinitionScope(
                      declarations.getDeclarationId(*global)));
  }
}

void DeclarationAnalyzer::analyzeVariableDeclaration(
    sun::ast::VariableCreationAST& varCreate) {
  if (varCreate.isCExtern()) {
    analyzeExternVariable(varCreate);
    return;
  }

  TypePtr declaredType;
  const auto prepared = ctx_.getPreparedGlobalType(varCreate);
  if (prepared != nullptr) {
    declaredType = prepared;
  } else if (varCreate.hasTypeAnnotation()) {
    checkAnnotationLifetimes(*varCreate.getTypeAnnotation(),
                             varCreate.getLocation());
    declaredType = sema_.typeResolver().typeAnnotationToType(
        *varCreate.getTypeAnnotation());
  }

  const auto initializerType =
      analyzeVariableInitializer(varCreate, declaredType);
  const auto type =
      resolveVariableBinding(varCreate, declaredType, initializerType);
  validateVariableStorageType(varCreate, type);

  if (!prepared) {
    ctx_.declareVariable(
        varCreate.getName(), type,
        /*isParam=*/false, varCreate.isConst(),
        ctx_.declarationRegistry().getDeclarationId(varCreate));
  }
  ctx_.expressionFacts().setExpressionType(varCreate, type);
  sema_.declarations().prepareVariableDeclaration(varCreate, type);
  sema_.analysisResult().recordVariable(varCreate, type);
}

void DeclarationAnalyzer::collectSourceVariable(
    sun::ast::VariableCreationAST& variable) {
  if (!variable.hasTypeAnnotation() || ctx_.expressionFacts().get(variable) ||
      ctx_.getPreparedGlobalType(variable)) {
    return;
  }
  checkAnnotationLifetimes(*variable.getTypeAnnotation(),
                           variable.getLocation());
  const auto type =
      sema_.typeResolver().typeAnnotationToType(*variable.getTypeAnnotation());
  validateVariableStorageType(variable, type);
  const auto localId = ctx_.declarationRegistry().getDeclarationId(variable);
  ctx_.declareVariable(variable.getName(), type, false, variable.isConst(),
                       localId);
  setModuleVariableMetadata(variable);
  ctx_.retainPreparedGlobalType(variable, type);
  sema_.declarations().prepareVariableDeclaration(variable, type);
}

void DeclarationAnalyzer::collectExternVariable(
    sun::ast::VariableCreationAST& varCreate) {
  if (!varCreate.hasTypeAnnotation()) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' requires an explicit type",
                     varCreate.getLocation());
  }

  TypePtr type =
      sema_.typeResolver().typeAnnotationToType(*varCreate.getTypeAnnotation());
  ctx_.expressionFacts().setExpressionType(varCreate, type);

  if (const auto* found =
          ctx_.currentScope().findVariable(varCreate.getName())) {
    if (!found->isCExtern || !found->type || !type ||
        !found->type->equals(*type)) {
      logAndThrowError("Conflicting declaration of extern variable '" +
                           varCreate.getName() + "'",
                       varCreate.getLocation());
    }
    return;
  }

  ctx_.declareVariable(varCreate.getName(), type, false, false,
                       ctx_.declarationRegistry().getDeclarationId(varCreate));
  setModuleVariableMetadata(varCreate);
  sema_.declarations().prepareVariableDeclaration(varCreate, type);
  sema_.analysisResult().recordVariable(varCreate, type);
}

void DeclarationAnalyzer::analyzeExternVariable(
    sun::ast::VariableCreationAST& varCreate) {
  if (!ctx_.isAtModuleLevel()) {
    logAndThrowError("Extern variables are only allowed at module scope",
                     varCreate.getLocation());
  }
  if (!varCreate.hasTypeAnnotation()) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' requires an explicit type",
                     varCreate.getLocation());
  }
  if (varCreate.hasValue()) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' cannot have an initializer",
                     varCreate.getLocation());
  }
  TypePtr type = ctx_.expressionFacts().get(varCreate);
  if (!type) {
    type = sema_.typeResolver().typeAnnotationToType(
        *varCreate.getTypeAnnotation());
    ctx_.expressionFacts().setExpressionType(varCreate, type);
  }
  if (!sun::semantic_analysis::c_abi::isValue(type)) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' has type '" + type->toDisplayString() +
                         "', which has no C equivalent",
                     varCreate.getLocation());
  }
}

TypePtr DeclarationAnalyzer::analyzeVariableInitializer(
    sun::ast::VariableCreationAST& varCreate, const TypePtr& declaredType) {
  sema_.analyzeExpr(const_cast<ExprAST&>(*varCreate.getValue()), declaredType);
  TypePtr rhsType = ctx_.expressionFacts().get(*(varCreate.getValue()));

  if (varCreate.getValue()->getType() == ASTNodeType::UNSAFE_BLOCK &&
      sun::semantic_analysis::alwaysExits(ctx_.expressionFacts(),
                                          *varCreate.getValue())) {
    logAndThrowError(
        "Cannot bind '" + varCreate.getName() +
            "' to this unsafe block: it always leaves the function through a "
            "`return` or `throw`, so it never produces a value. Move the "
            "`return` out of the block.",
        varCreate.getLocation());
  }

  return rhsType;
}

bool DeclarationAnalyzer::checkVariableBorrow(
    const sun::ast::VariableCreationAST& varCreate, const TypePtr& declaredType,
    const TypePtr& rhsType) {
  if (declaredType && declaredType->isReference() && rhsType &&
      !rhsType->isReference()) {
    auto referenced =
        static_cast<sun::types::ReferenceType*>(declaredType.get())
            ->getReferencedType();
    if (referenced->isInterface() ? isAssignableTo(rhsType, declaredType)
                                  : isAssignableTo(rhsType, referenced)) {
      if (!isBorrowableLvalue(*varCreate.getValue())) {
        logAndThrowError("Cannot bind reference '" + varCreate.getName() +
                             "' to a temporary - a reference must bind a "
                             "variable, field, or array element",
                         varCreate.getLocation());
      }
      validateReferenceTarget(*varCreate.getValue(),
                              sun::types::isMutableRef(declaredType),
                              varCreate.getLocation());
      return true;
    }
  }
  return false;
}

TypePtr DeclarationAnalyzer::resolveVariableBinding(
    sun::ast::VariableCreationAST& varCreate, const TypePtr& declaredType,
    const TypePtr& rhsType) {
  const bool bindsBorrow =
      checkVariableBorrow(varCreate, declaredType, rhsType);
  if (!bindsBorrow) {
    sema_.expressions().checkMoveSource(*varCreate.getValue(),
                                        varCreate.getLocation());
  }

  if (!declaredType) {
    return rhsType;
  }
  if (!bindsBorrow &&
      !sema_.expressions().coerceAssignmentValue(
          const_cast<ExprAST&>(*varCreate.getValue()), declaredType)) {
    logAndThrowError("Cannot assign value of type '" +
                         rhsType->toDisplayString() + "' to variable '" +
                         varCreate.getName() + "' of type '" +
                         declaredType->toDisplayString() + "'",
                     varCreate.getLocation());
  }
  return declaredType;
}

void DeclarationAnalyzer::validateVariableStorageType(
    const sun::ast::VariableCreationAST& varCreate, const TypePtr& type) {
  if (type && sun::types::unwrapRef(type)->isVoid()) {
    logAndThrowError(
        varCreate.hasTypeAnnotation()
            ? "Variable '" + varCreate.getName() + "' cannot have type 'void'"
            : "Cannot infer a type for variable '" + varCreate.getName() +
                  "': the value assigned to it produces no result",
        varCreate.getLocation());
  }

  validateTypeParameter(type, varCreate);

  if (ctx_.isAtModuleLevel() && sun::types::typeIsFrameCarrying(type)) {
    logAndThrowError(
        "a module-level variable cannot have the frame-carrying type '" +
            type->toDisplayString() +
            "' - it can hold a lambda whose captured environment lives in a "
            "stack frame, and the global would outlive that frame",
        varCreate.getLocation());
  }
}

void DeclarationAnalyzer::validateReferenceTarget(
    const ExprAST& target, bool isMutable,
    const sun::support::SourceLocation& location) {
  sema_.expressions().validateBorrowTarget(target, location);
  if (isMutable) {
    sema_.expressions().requireMutablePlace(
        target, "take a mutable reference to", location);
  }
}

void DeclarationAnalyzer::analyzeReferenceCreation(
    sun::ast::ReferenceCreationAST& refCreate) {
  // Analyze the target expression
  sema_.analyzeExpr(const_cast<ExprAST&>(*refCreate.getTarget()));

  validateReferenceTarget(*refCreate.getTarget(), refCreate.isMutable(),
                          refCreate.getLocation());
  // Determine the type of the referenced expression. Rebinding through
  // another reference borrows the same referent, not the reference.
  TypePtr targetType = unwrapRef(
      requireResolvedType(ctx_.expressionFacts(), *refCreate.getTarget()));
  // Create reference type: ref(T) or const ref(T)
  TypePtr refType = requireInferredType(
      sun::semantic_analysis::type_analysis::TypeInferer::reference(
          targetType, refCreate.isMutable()),
      refCreate.getLocation(), "Cannot determine reference target type");
  // Declare the reference variable
  ctx_.declareVariable(refCreate.getName(), refType, false, false,
                       ctx_.declarationRegistry().getDeclarationId(refCreate));
  // Set the resolved type
  ctx_.expressionFacts().setExpressionType(refCreate, refType);
  sema_.declarations().prepareBinding(
      ctx_.declarationRegistry().getDeclarationId(refCreate), refType);
  sema_.analysisResult().recordReference(refCreate, refType);
}

void DeclarationAnalyzer::prepareFunctionDeclaration(DeclarationId localId) {
  const auto& function =
      *ctx_.analysisSession().getDeclarationSyntax<ast::FunctionAST>(localId);
  const auto owner =
      ctx_.declarationRegistry().getDeclarationRecord(localId).owner;
  const bool member =
      owner && (ctx_.declarationRegistry().getSourceKind(owner) ==
                    semantic_analysis::DeclarationKind::Class ||
                ctx_.declarationRegistry().getSourceKind(owner) ==
                    semantic_analysis::DeclarationKind::Interface);
  const bool forward = !member && function.isExtern() &&
                       !function.isCExtern() && !function.isPrecompiled();
  auto& registry = ctx_.declarationRegistry();
  const auto& prepared =
      registry.getDeclarationRecord<FunctionDeclarationRecord>(localId);
  if (prepared.type || prepared.generic) {
    if (prepared.externalSymbol.empty() && registry.getPersistentId(localId)) {
      registry.getMutableDeclarationRecord<FunctionDeclarationRecord>(localId)
          .externalSymbol = registry.getLinkerSymbol(localId, "function");
    }
    return;
  }
  using namespace program;
  /** Validate a registered dependency without selecting semantic output. */
  const auto retainDeclarationIdentity = [&](DeclarationId id) {
    registry.getDeclarationRecord(id);
    return id;
  };
  const auto& proto = function.getProto();
  const auto resolved =
      ctx_.analysisSession().isTemplate(proto)
          ? CallableInputs{}
          : ctx_.analysisSession().getCallableSignature(localId);
  const auto id = retainDeclarationIdentity(localId);
  auto record =
      registry.getDeclarationRecord<FunctionDeclarationRecord>(localId);
  record.name = proto.getName();
  record.qualifiedName = ctx_.analysisSession().getDeclarationName(localId);
  record.visibility = function.getVisibility();
  record.isForwardDeclaration = forward;
  record.definition = forward                    ? DefinitionKind::Contract
                      : function.isCExtern()     ? DefinitionKind::Foreign
                      : function.isPrecompiled() ? DefinitionKind::Imported
                                                 : DefinitionKind::Executable;
  const auto& identity =
      ctx_.declarationRegistry().getDeclarationRecord(localId);
  const auto specialization =
      ctx_.analysisSession().specializer.getSpecialization(localId);
  record.bundleHash = identity.bundleHash;
  const auto* ownerSyntax =
      identity.owner
          ? dynamic_cast<const ast::ClassDefinitionAST*>(
                ctx_.analysisSession().getDeclarationSyntax(identity.owner))
          : nullptr;
  if (ownerSyntax && ownerSyntax->isPrecompiled() && !function.isCExtern() &&
      !specialization &&
      !ctx_.analysisSession().specializer.getSpecialization(identity.owner)) {
    record.definition = DefinitionKind::Imported;
  }
  const auto methodOwner =
      ownerSyntax && ownerSyntax->isPartial() && ctx_.getCurrentClass()
          ? ctx_.getCurrentClass()->getDeclarationId()
          : identity.owner;
  record.owner =
      methodOwner ? retainDeclarationIdentity(methodOwner) : DeclarationId{};
  record.module = identity.module ? retainDeclarationIdentity(identity.module)
                                  : DeclarationId{};
  record.externalSymbol =
      function.isCExtern()                           ? proto.getLinkName()
      : proto.getName() == "main" && !identity.owner ? "main"
      : ctx_.declarationRegistry().getPersistentId(id)
          ? ctx_.declarationRegistry().getLinkerSymbol(id, "function")
          : std::string{};
  if (methodOwner && ctx_.declarationRegistry().getSourceKind(methodOwner) ==
                         semantic_analysis::DeclarationKind::Class) {
    for (const auto& member :
         ctx_.types()->getClass(methodOwner)->getMethods()) {
      if (member.declarationId == localId) {
        record.isInheritedDefault = bool(member.defaultImplementation);
        break;
      }
    }
  }
  if (ctx_.analysisSession().isTemplate(proto)) {
    record.definition = DefinitionKind::Template;
    record.templateCanThrow = proto.canThrow();
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(function)
                                        .SerializeAsString(),
                                    {}};
    publishLifetimeParameters(record, id);
    registry.defineDeclaration(localId, record,
                               registry.getDeclarationState(localId));
    return;
  }
  if (!resolved.returnType) {
    support::logAndThrowError(
        "Missing resolved function signature for '" + proto.getName() + "'",
        function.getLocation());
  }
  auto ownerClass =
      identity.owner &&
              ctx_.declarationRegistry().getSourceKind(identity.owner) ==
                  semantic_analysis::DeclarationKind::Class
          ? ctx_.types()->getClass(methodOwner)
          : nullptr;
  if (ownerClass) {
    record.owner = retainDeclarationIdentity(ownerClass->getDeclarationId());
  }
  auto ownerInterface =
      identity.owner &&
              ctx_.declarationRegistry().getSourceKind(identity.owner) ==
                  semantic_analysis::DeclarationKind::Interface
          ? ctx_.types()->getInterface(identity.owner)
          : nullptr;
  if (ownerInterface) {
    record.definition = DefinitionKind::Contract;
  }
  record.isConstMethod = proto.isConstMethod();
  record.isConstructor =
      identity.owner &&
      ctx_.declarationRegistry().getSourceKind(identity.owner) ==
          semantic_analysis::DeclarationKind::Class &&
      proto.getName() == "init";
  record.lifetimes.results.push_back(
      getLifetimeContract(resolved.returnType, id));
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.requiresUnsafe = resolved.isCExtern || proto.isUnsafeMethod();
  signature.isCVariadic = proto.isCVariadic();
  signature.canThrow = resolved.canThrow;
  signature.result = ctx_.types()->internFrontendType(resolved.returnType);
  std::vector<std::pair<DeclarationId, ParameterDeclarationRecord>> parameters;
  parameters.reserve(resolved.paramTypes.size() + 1);
  if (ownerClass || ownerInterface) {
    const auto receiver = ctx_.declarationRegistry().registerDeclaration(
        semantic_analysis::DeclarationKind::Parameter, "this", localId,
        identity.module, {}, {}, "receiver", 0);
    TypeRecord reference;
    reference.kind = TypeKind::Reference;
    reference.element = ctx_.types()->internFrontendType(
        ownerClass ? sun::types::TypePtr(ownerClass)
                   : sun::types::TypePtr(ownerInterface));
    reference.isMutable = !proto.isConstMethod();
    ParameterDeclarationRecord parameter;
    parameter.name = "this";
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type = ctx_.types()->internType(reference);
    parameter.origins = record.origins;
    const auto published = retainDeclarationIdentity(receiver);
    parameters.emplace_back(published, parameter);
    record.receiver = published;
    signature.receiver = parameter.type;
  }
  for (size_t i = 0; i < resolved.paramTypes.size(); ++i) {
    const bool packed = i >= proto.getArgs().size();
    const auto packIndex = i - proto.getArgs().size();
    const auto parameterId =
        packed ? ctx_.declarationRegistry().getVariadicParameters(proto).at(
                     packIndex)
               : ctx_.declarationRegistry().getSourceParameters(proto).at(i);
    ParameterDeclarationRecord parameter;
    parameter.name = packed
                         ? proto.getVariadicParam().getElementLabel(packIndex)
                         : proto.getArgs()[i].first;
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type =
        ctx_.types()->internFrontendType(resolved.paramTypes.at(i));
    parameter.lifetimes = getLifetimeContract(resolved.paramTypes.at(i), id);
    if (ownerClass && !packed && !proto.getArgs()[i].second.isLambda() &&
        resolved.paramTypes[i]->isLambda() &&
        static_cast<const sun::types::LambdaType&>(*resolved.paramTypes[i])
            .hasRefCaptures()) {
      parameter.lifetimes.lifetime = {LifetimeKind::Receiver, {}};
    }
    record.lifetimes.parameters.push_back(parameter.lifetimes);
    parameter.origins = record.origins;
    const auto parameterOutput = retainDeclarationIdentity(parameterId);
    parameters.emplace_back(parameterOutput, parameter);
    if (record.parameters.at(i) != parameterOutput) {
      support::logAndThrowError(
          "Parameter preparation changed its registered identity");
    }
    signature.parameters.push_back(parameter.type);
  }
  record.type = ctx_.types()->internType(signature);
  if (specialization) {
    const auto& selected = *specialization;
    Specialization key;
    key.origin = retainDeclarationIdentity(selected.source);
    key.enclosing = selected.enclosing
                        ? retainDeclarationIdentity(selected.enclosing)
                        : DeclarationId{};
    for (const auto& argument : selected.arguments) {
      key.arguments.push_back(ctx_.types()->internFrontendType(argument));
    }
    if (selected.variadic) {
      key.variadic.emplace();
      for (const auto& argument : *selected.variadic) {
        key.variadic->push_back(ctx_.types()->internFrontendType(argument));
      }
    }
    record.specialization = key;
  }
  // Publish binders only after the entire function contract is constructed.
  // Failed preparation leaves registered parameter contracts untouched.
  publishLifetimeParameters(record, id);
  for (const auto& [parameterId, parameter] : parameters) {
    registry.defineDeclaration(parameterId, parameter);
  }
  registry.defineDeclaration(localId, record, DeclarationState::Declared);
  ctx_.completeCallablePreparation(localId);
}

void DeclarationAnalyzer::prepareMethodDeclarations(
    const sun::types::TypePtr& type) {
  if (type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  /** Publish each method after its nominal analysis has resolved the inputs. */
  const auto prepareMethods = [&](const auto& methods) {
    for (const auto& method : methods) {
      if (ctx_.analysisSession().getDeclarationSyntax<ast::FunctionAST>(
              method.declarationId)) {
        prepareFunctionDeclaration(method.declarationId);
      }
    }
  };
  if (type->isClass()) {
    prepareMethods(
        static_cast<const sun::types::ClassType&>(*type).getMethods());
  } else if (type->isInterface()) {
    prepareMethods(
        static_cast<const sun::types::InterfaceType&>(*type).getMethods());
  }
}

void DeclarationAnalyzer::prepareDeclarationFunctions(
    const sun::ast::ExprAST& syntax) {
  if (const auto* function = dynamic_cast<const ast::FunctionAST*>(&syntax)) {
    prepareFunctionDeclaration(
        ctx_.declarationRegistry().getDeclarationId(*function));
  } else if (const auto* definition =
                 dynamic_cast<const ast::ClassDefinitionAST*>(&syntax);
             definition && definition->isGeneric()) {
    for (const auto& method : definition->getMethods()) {
      if (ctx_.analysisSession().isTemplate(method.function->getProto())) {
        prepareFunctionDeclaration(
            ctx_.declarationRegistry().getDeclarationId(*method.function));
      }
    }
  }
}

void DeclarationAnalyzer::publishLifetimeParameters(
    GenericDeclarationRecord& record, DeclarationId owner) {
  auto& registry = ctx_.declarationRegistry();
  record.lifetimeParameters =
      registry.getDeclarationRecord(owner).getLifetimeParameters();
  for (auto parameterId : record.lifetimeParameters) {
    auto parameter = registry.getDeclarationRecord(parameterId).clone();
    parameter->origins = record.origins;
    registry.defineDeclaration(parameterId, *parameter);
  }
}

void DeclarationAnalyzer::prepareIntrinsicDeclarations() {
  using namespace program;
  auto& registry = ctx_.declarationRegistry();
  for (const auto& [id, construction] : ctx_.analysisSession().declarations) {
    if (!construction.intrinsicPrototype ||
        construction.intrinsicPrototype->isGeneric() ||
        registry.getDeclarationRecord(id).getType()) {
      continue;
    }
    const auto& prototype = *construction.intrinsicPrototype;
    const auto inputs = ctx_.analysisSession().getCallableSignature(id);
    auto record = registry.getDeclarationRecord<FunctionDeclarationRecord>(id);
    record.definition = DefinitionKind::Contract;
    record.qualifiedName = inputs.qualifiedName;
    TypeRecord signature;
    signature.kind = TypeKind::Function;
    signature.result = ctx_.types()->internFrontendType(inputs.returnType);
    signature.canThrow = inputs.canThrow;
    signature.isCVariadic = inputs.isCVariadic;
    std::vector<ParameterDeclarationRecord> parameters;
    parameters.reserve(inputs.paramTypes.size());
    for (size_t i = 0; i < inputs.paramTypes.size(); ++i) {
      ParameterDeclarationRecord parameter;
      parameter.name = prototype.getArgs().at(i).first;
      parameter.owner = id;
      parameter.type = ctx_.types()->internFrontendType(inputs.paramTypes[i]);
      parameters.push_back(parameter);
      record.lifetimes.parameters.push_back({});
      signature.parameters.push_back(parameter.type);
    }
    record.type = ctx_.types()->internType(signature);
    record.lifetimes.results.push_back({});
    // Reserve and publish binders only after signature construction succeeds.
    for (const auto& parameter : parameters) {
      const auto parameterId = registry.registerDeclaration(
          DeclarationKind::Parameter, parameter.name, id);
      registry.defineDeclaration(parameterId, parameter);
      record.parameters.push_back(parameterId);
    }
    registry.defineDeclaration(id, record, DeclarationState::Declared);
    ctx_.completeCallablePreparation(id);
  }
}

LifetimeUse DeclarationAnalyzer::getLifetimeUse(
    const std::string& name, DeclarationId declaration) const {
  if (name.empty()) {
    return {};
  }
  if (name == "_") {
    return {LifetimeKind::Anonymous, {}};
  }
  if (name == "static") {
    return {LifetimeKind::Static, {}};
  }
  const auto* scope =
      ctx_.analysisSession().getDeclarationParameterScope(declaration);
  if (const auto binding = scope->findLifetime(name)) {
    return *binding;
  }
  support::logAndThrowError("use of undeclared lifetime '" + name);
}

LifetimeContract DeclarationAnalyzer::getLifetimeContract(
    const sun::types::TypePtr& resolved, DeclarationId declaration) const {
  LifetimeContract contract;
  if (resolved->isFunction()) {
    const auto& function =
        static_cast<const sun::types::FunctionType&>(*resolved);
    for (const auto& parameter : function.getParamTypes()) {
      contract.parameters.push_back(
          getLifetimeContract(parameter, declaration));
    }
    contract.results.push_back(
        getLifetimeContract(function.getReturnType(), declaration));
  } else if (resolved->isLambda()) {
    const auto& lambda = static_cast<const sun::types::LambdaType&>(*resolved);
    contract.lifetime = getLifetimeUse(lambda.getLifetimeName(), declaration);
    for (const auto& parameter : lambda.getParamTypes()) {
      contract.parameters.push_back(
          getLifetimeContract(parameter, declaration));
    }
    contract.results.push_back(
        getLifetimeContract(lambda.getReturnType(), declaration));
  } else if (resolved->isReference()) {
    const auto& reference =
        static_cast<const sun::types::ReferenceType&>(*resolved);
    contract.lifetime =
        getLifetimeUse(reference.getLifetimeName(), declaration);
    for (const auto& name : reference.getClassLifetimeArgs()) {
      contract.arguments.push_back(getLifetimeUse(name, declaration));
    }
  }
  return contract;
}

void DeclarationAnalyzer::prepareLambdaDeclaration(DeclarationId id,
                                                   sun::types::TypePtr type) {
  using namespace program;
  const auto& lambda =
      *ctx_.analysisSession().getDeclarationSyntax<ast::LambdaAST>(id);
  const auto inputs = ctx_.analysisSession().getCallableSignature(id);
  if (type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  for (const auto& capture : inputs.captures) {
    if (type_analysis::mentionsTypeParameter(capture.type)) {
      return;
    }
  }
  auto& registry = ctx_.declarationRegistry();
  auto record = registry.getDeclarationRecord<LambdaDeclarationRecord>(id);
  record.name = lambda.getProto().getName();
  record.qualifiedName = inputs.qualifiedName;
  record.type = ctx_.types()->internFrontendType(type);
  record.definition = DefinitionKind::Executable;
  if (registry.getPersistentId(id)) {
    record.externalSymbol = registry.getLinkerSymbol(id, "lambda");
  }
  record.lifetimes.results = {getLifetimeContract(inputs.returnType, id)};
  record.lifetimes.parameters.clear();
  record.captures.clear();
  for (const auto& capture : inputs.captures) {
    const auto mode = capture.kind == CaptureKind::Owned ? CaptureMode::Move
                      : capture.kind == CaptureKind::Borrow
                          ? (capture.isConst ? CaptureMode::Borrow
                                             : CaptureMode::BorrowMutable)
                          : CaptureMode::Copy;
    auto captureType = ctx_.types()->internFrontendType(capture.type);
    if (capture.kind == CaptureKind::Borrow) {
      TypeRecord reference;
      reference.kind = TypeKind::Reference;
      reference.element = captureType;
      reference.isMutable = !capture.isConst;
      captureType = ctx_.types()->internType(reference);
    }
    record.captures.push_back(
        {capture.declarationId, captureType, capture.isConst, mode});
  }
  std::vector<std::pair<DeclarationId, ParameterDeclarationRecord>> parameters;
  parameters.reserve(inputs.paramTypes.size());
  for (size_t index = 0; index < inputs.paramTypes.size(); ++index) {
    const auto parameterId =
        registry.getSourceParameters(lambda.getProto()).at(index);
    auto parameter =
        registry.getDeclarationRecord<ParameterDeclarationRecord>(parameterId);
    parameter.name = lambda.getProto().getArgs()[index].first;
    parameter.type = ctx_.types()->internFrontendType(inputs.paramTypes[index]);
    parameter.lifetimes = getLifetimeContract(inputs.paramTypes[index], id);
    record.lifetimes.parameters.push_back(parameter.lifetimes);
    parameters.emplace_back(parameterId, parameter);
  }
  // A later invalid parameter must not expose earlier parameter contracts.
  publishLifetimeParameters(record, id);
  for (const auto& [parameterId, parameter] : parameters) {
    registry.defineDeclaration(parameterId, parameter);
  }
  registry.defineDeclaration(id, record, DeclarationState::Declared);
  ctx_.completeCallablePreparation(id);
  if (!record.captures.empty()) {
    const auto environment = registry.registerDeclaration(
        DeclarationKind::Variable, "lambda.environment", record.owner,
        record.module, {}, id, "environment");
    prepareBinding(environment, sun::types::Types::Bool());
    sema_.analysisResult().generatedStorage[{id, "environment"}] = environment;
  }
}

void DeclarationAnalyzer::prepareBinding(DeclarationId id,
                                         sun::types::TypePtr type) {
  if (type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  auto& registry = ctx_.declarationRegistry();
  auto record = registry.getDeclarationRecord(id).clone();
  if (auto* typed = dynamic_cast<TypedDeclarationRecord*>(record.get())) {
    typed->type = ctx_.types()->internFrontendType(type);
    registry.defineDeclaration(id, *record);
  }
}

DeclarationId DeclarationAnalyzer::getReceiver(
    const ast::FunctionAST& function) const {
  const auto& record =
      ctx_.declarationRegistry()
          .getDeclarationRecord<FunctionDeclarationRecord>(
              ctx_.declarationRegistry().getDeclarationId(function));
  return record.receiver;
}

using namespace program;

void DeclarationAnalyzer::prepareDeclaration(const ExprAST& syntax,
                                             bool imported) {
  sema_.analysisResult().selectDeclaration(
      ctx_.declarationRegistry().getDeclarationId(syntax));
  using namespace program;
  const auto* expression = &syntax;
  if (expression->getType() == ast::ASTNodeType::MOON_SCOPE ||
      expression->getType() == ast::ASTNodeType::MODULE) {
    const auto localId = ctx_.declarationRegistry().getDeclarationId(syntax);
    sema_.analysisResult().selectDeclaration(localId);
    const auto& identity =
        ctx_.declarationRegistry().getDeclarationRecord(localId);
    requireDeclaration(localId);
    auto& record =
        ctx_.declarationRegistry()
            .getMutableDeclarationRecord<ModuleDeclarationRecord>(localId);
    record.definition =
        imported ? DefinitionKind::Imported : DefinitionKind::Data;
    record.name = identity.name;
    record.owner =
        identity.owner ? requireDeclaration(identity.owner) : DeclarationId{};
    record.module =
        identity.module ? requireDeclaration(identity.module) : DeclarationId{};
    record.bundleHash = identity.bundleHash;

    return;
  }
  if (const auto* definition =
          dynamic_cast<const ast::ClassDefinitionAST*>(expression)) {
    if (definition->isPartial()) {
      return;
    }
    if (definition->isGeneric()) {
      const auto local =
          ctx_.declarationRegistry().getDeclarationId(*(definition));
      const auto& identity =
          ctx_.declarationRegistry().getDeclarationRecord(local);
      requireDeclaration(local);
      auto& record =
          ctx_.declarationRegistry()
              .getMutableDeclarationRecord<ClassDeclarationRecord>(local);
      record.name = definition->getName();
      record.definition = DefinitionKind::Template;
      record.owner =
          identity.owner ? requireDeclaration(identity.owner) : DeclarationId{};
      record.module = identity.module ? requireDeclaration(identity.module)
                                      : DeclarationId{};
      record.bundleHash = identity.bundleHash;

      publishLifetimeParameters(record, requireDeclaration(local));
      record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                          .serialize(*definition)
                                          .SerializeAsString(),
                                      {}};
      for (const auto& method : definition->getMethods()) {
        if (ctx_.analysisSession().isTemplate(method.function->getProto())) {
          prepareFunctionDeclaration(
              ctx_.declarationRegistry().getDeclarationId(*method.function));
        }
      }
      if (!imported) {
        for (const auto& [instance, syntax] :
             ctx_.analysisSession().specializer.getClassInstances(
                 ctx_.declarationRegistry().getDeclarationId(*(definition)))) {
          if (syntax->isPrecompiled()) {
            prepareClassDeclaration(ctx_.types()->getClass(instance),
                                    syntax.get());
          }
        }
      }
      return;
    }
    const auto selected = ctx_.lookupClass(definition->getName());
    prepareClassDeclaration(selected, definition);
    return;
  }
  if (const auto* definition =
          dynamic_cast<const ast::InterfaceDefinitionAST*>(expression);
      definition && definition->isGeneric()) {
    const auto local =
        ctx_.declarationRegistry().getDeclarationId(*(definition));
    const auto& identity =
        ctx_.declarationRegistry().getDeclarationRecord(local);
    auto& record =
        ctx_.declarationRegistry()
            .getMutableDeclarationRecord<InterfaceDeclarationRecord>(local);
    record.name = definition->getName();
    record.definition = DefinitionKind::Template;
    record.owner =
        identity.owner ? requireDeclaration(identity.owner) : DeclarationId{};
    record.module =
        identity.module ? requireDeclaration(identity.module) : DeclarationId{};
    record.bundleHash = identity.bundleHash;

    publishLifetimeParameters(record, requireDeclaration(local));
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(*definition)
                                        .SerializeAsString(),
                                    {}};
    return;
  }
  if (const auto* enumeration =
          dynamic_cast<const ast::EnumDefinitionAST*>(expression);
      enumeration && enumeration->isGeneric()) {
    const auto local =
        ctx_.declarationRegistry().getDeclarationId(*(enumeration));
    const auto& identity =
        ctx_.declarationRegistry().getDeclarationRecord(local);
    requireDeclaration(local);
    auto& record =
        ctx_.declarationRegistry()
            .getMutableDeclarationRecord<EnumDeclarationRecord>(local);
    record.name = enumeration->getName();
    record.definition = DefinitionKind::Template;
    record.owner =
        identity.owner ? requireDeclaration(identity.owner) : DeclarationId{};
    record.module =
        identity.module ? requireDeclaration(identity.module) : DeclarationId{};
    record.bundleHash = identity.bundleHash;

    record.underlyingType = ctx_.types()->internFrontendType(
        sun::types::Types::fromString(enumeration->getUnderlyingTypeName()));
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(*enumeration)
                                        .SerializeAsString(),
                                    {}};
    return;
  }
  if (const auto* function = dynamic_cast<const ast::FunctionAST*>(expression);
      function && ctx_.analysisSession().isTemplate(function->getProto())) {
    if (!function->isExtern() || function->isCExtern()) {
      prepareFunctionDeclaration(
          ctx_.declarationRegistry().getDeclarationId(*function));
    }
    return;
  }
  support::logAndThrowError(
      "Unexpected declaration preparation request: " + syntax.toString(),
      syntax.getLocation());
}

void DeclarationAnalyzer::prepareClassDeclaration(
    sun::types::TypePtr type, const ast::ClassDefinitionAST* definition) {
  sema_.analysisResult().selectType(type);
  if (type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  const auto& selected = static_cast<const sun::types::ClassType&>(*type);
  const auto& identity = ctx_.declarationRegistry().getDeclarationRecord(
      selected.getDeclarationId());
  const auto specialization =
      ctx_.analysisSession().specializer.getSpecialization(
          selected.getDeclarationId());
  const auto local = selected.getDeclarationId();
  /** Retain method signatures, including defaults added after initial
   * collection.
   */
  auto prepareMethodSignatures = [&] {
    if (!definition) {
      return;
    }
    for (const auto& method : definition->getMethods()) {
      prepareFunctionDeclaration(
          ctx_.declarationRegistry().getDeclarationId(*method.function));
    }
  };
  if (ctx_.isNominalContractPrepared(selected.getDeclarationId())) {
    prepareMethodSignatures();
    return;
  }
  auto& record =
      ctx_.declarationRegistry()
          .getMutableDeclarationRecord<ClassDeclarationRecord>(local);
  record.type = ctx_.types()->internFrontendType(type);
  record.isException = selected.isException();
  if (record.isException) {
    for (const auto& field : selected.getFields()) {
      record.exceptionFieldSignature +=
          ":" + field.name + ":" + field.type->toString();
    }
  }
  if (selected.getExceptionParent()) {
    record.exceptionParent =
        ctx_.types()->internFrontendType(selected.getExceptionParent());
  }
  record.destructor = selected.getDeinitializer()
                          ? requireDeclaration(selected.getDeinitializer())
                          : DeclarationId{};
  record.name = identity.name;
  record.owner =
      identity.owner ? requireDeclaration(identity.owner) : DeclarationId{};
  record.module =
      identity.module ? requireDeclaration(identity.module) : DeclarationId{};
  if (specialization) {
    const auto& instance = *specialization;
    Specialization key;
    key.origin = requireDeclaration(instance.source);
    key.enclosing = instance.enclosing ? requireDeclaration(instance.enclosing)
                                       : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(ctx_.types()->internFrontendType(argument));
    }
    record.specialization = key;
  }

  record.bundleHash = identity.bundleHash;
  const auto owner = requireDeclaration(selected.getDeclarationId());

  publishLifetimeParameters(record, owner);
  for (const auto& field : selected.getFields()) {
    record.fields.push_back(requireDeclaration(field.declarationId));
  }
  ctx_.markNominalContractPrepared(local);
  for (const auto& field : selected.getFields()) {
    FieldDeclarationRecord member;
    member.name = field.name;
    member.type = ctx_.types()->internFrontendType(field.type);
    member.owner = owner;
    member.module = record.module;

    member.lifetimes = getLifetimeContract(field.type, owner);
    ctx_.declarationRegistry().defineDeclaration(
        requireDeclaration(field.declarationId), member);
  }
  prepareMethodSignatures();
}

void DeclarationAnalyzer::prepareInterfaceDeclaration(
    sun::types::TypePtr type, const ast::InterfaceDefinitionAST& definition) {
  sema_.analysisResult().selectType(type);
  if (type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  using namespace program;
  const auto& selected = static_cast<const sun::types::InterfaceType&>(*type);
  const auto local = selected.getDeclarationId();
  if (!ctx_.markNominalContractPrepared(local)) {
    return;
  }
  const auto& identity = ctx_.declarationRegistry().getDeclarationRecord(local);
  const auto specialization =
      ctx_.analysisSession().specializer.getSpecialization(local);
  const auto owner = requireDeclaration(local);
  InterfaceDeclarationRecord record;
  record.name = definition.getName();
  record.type = ctx_.types()->internFrontendType(type);
  record.owner =
      identity.owner ? requireDeclaration(identity.owner) : DeclarationId{};
  record.module =
      identity.module ? requireDeclaration(identity.module) : DeclarationId{};
  record.bundleHash = identity.bundleHash;

  if (specialization) {
    const auto& instance = *specialization;
    Specialization key;
    key.origin = requireDeclaration(instance.source);
    key.enclosing = instance.enclosing ? requireDeclaration(instance.enclosing)
                                       : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(ctx_.types()->internFrontendType(argument));
    }
    record.specialization = key;
  }
  publishLifetimeParameters(record, owner);
  for (const auto& field : selected.getFields()) {
    record.fields.push_back(requireDeclaration(field.declarationId));
    if (ctx_.declarationRegistry()
            .getDeclarationRecord(field.declarationId)
            .owner != local) {
      continue;
    }
    FieldDeclarationRecord requirement;
    requirement.name = field.name;
    requirement.type = ctx_.types()->internFrontendType(field.type);
    requirement.owner = owner;
    requirement.module = record.module;

    requirement.lifetimes = getLifetimeContract(field.type, owner);
    ctx_.declarationRegistry().defineDeclaration(
        requireDeclaration(field.declarationId), requirement);
  }
  ctx_.declarationRegistry().defineDeclaration(owner, record);
  for (const auto& member : selected.getMethods()) {
    if (ctx_.declarationRegistry()
            .getDeclarationRecord(member.declarationId)
            .owner != local) {
      continue;
    }
    const auto* function = dynamic_cast<const ast::FunctionAST*>(
        ctx_.analysisSession().getDeclarationSyntax(member.declarationId));
    if (!function) {
      support::logAndThrowError(
          "Interface method has no prepared source signature",
          definition.getLocation());
    }
    prepareFunctionDeclaration(
        ctx_.declarationRegistry().getDeclarationId(*function));
  }
}

void DeclarationAnalyzer::prepareClassContracts(DeclarationId id) {
  if (!ctx_.isNominalContractPrepared(id) ||
      ctx_.analysisSession().specializer.isPreparing(id)) {
    return;
  }
  const auto selected = ctx_.types()->getClass(id);
  auto& record = ctx_.declarationRegistry()
                     .getMutableDeclarationRecord<ClassDeclarationRecord>(id);
  record.destructor = selected->getDeinitializer()
                          ? requireDeclaration(selected->getDeinitializer())
                          : DeclarationId{};

  record.interfaces.clear();
  record.interfaceMethods.clear();
  std::set<DeclarationId> requirements;
  for (auto interface : selected->getImplementedInterfaces()) {
    record.interfaces.push_back(ctx_.types()->internFrontendType(
        ctx_.types()->getInterface(interface)));
    for (const auto& method :
         ctx_.types()->getInterface(interface)->getMethods()) {
      if (!method.isGeneric() &&
          requirements.insert(method.declarationId).second) {
        const auto implementation =
            selected->getInterfaceMethod(method.declarationId);

        record.interfaceMethods.emplace_back(
            requireDeclaration(method.declarationId),
            requireDeclaration(implementation));
      }
    }
  }
}

void DeclarationAnalyzer::prepareEnumDeclaration(
    const sun::types::TypePtr& resolved) {
  if (type_analysis::mentionsTypeParameter(resolved)) {
    return;
  }
  sema_.analysisResult().selectType(resolved);
  const auto& enumeration = static_cast<const sun::types::EnumType&>(*resolved);
  const auto localId = enumeration.getDeclarationId();
  if (!ctx_.markNominalContractPrepared(localId)) {
    return;
  }
  const auto selected = ctx_.types()->internFrontendType(resolved);
  const auto id = requireDeclaration(localId);
  const auto& identity =
      ctx_.declarationRegistry().getDeclarationRecord(localId);
  const auto specialization =
      ctx_.analysisSession().specializer.getSpecialization(localId);

  EnumDeclarationRecord definition;
  definition.name = identity.name;
  definition.type = selected;
  definition.underlyingType =
      ctx_.types()->internFrontendType(enumeration.getUnderlyingType());

  definition.owner =
      identity.owner ? requireDeclaration(identity.owner) : DeclarationId{};
  definition.module =
      identity.module ? requireDeclaration(identity.module) : DeclarationId{};
  definition.bundleHash = identity.bundleHash;
  if (specialization) {
    const auto& instance = *specialization;
    Specialization key;
    key.origin = requireDeclaration(instance.source);
    key.enclosing = instance.enclosing ? requireDeclaration(instance.enclosing)
                                       : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(ctx_.types()->internFrontendType(argument));
    }
    definition.specialization = key;
  }

  ctx_.declarationRegistry().defineDeclaration(id, definition);
  for (const auto& variant : enumeration.getVariants()) {
    VariantDeclarationRecord member;
    member.name = variant.name;
    member.type = selected;
    member.owner = id;
    member.module = definition.module;

    member.variantTag = variant.value;
    for (const auto& payload : variant.payloadTypes) {
      member.payloadTypes.push_back(ctx_.types()->internFrontendType(payload));
    }
    ctx_.declarationRegistry().defineDeclaration(
        requireDeclaration(variant.declarationId), member);
  }
}

VariableDeclarationRecord DeclarationAnalyzer::resolveVariableRecord(
    const ast::VariableCreationAST& variable,
    sun::types::TypePtr resolvedType) {
  using namespace program;
  const auto localId = ctx_.declarationRegistry().getDeclarationId(variable);
  VariableDeclarationRecord record;
  record.name = variable.getName();
  record.isConst = variable.isConst();
  const auto owner =
      ctx_.declarationRegistry().getDeclarationRecord(localId).owner;
  const bool global = isGlobalVariable(localId);
  if (global && resolvedType->isEnum() &&
      static_cast<const sun::types::EnumType&>(*resolvedType).hasPayload()) {
    support::logAndThrowError(
        "Global variables of payload-carrying enum types are not yet supported",
        variable.getLocation());
  }
  record.owner = owner ? requireDeclaration(owner) : DeclarationId{};
  const auto module =
      ctx_.declarationRegistry().getDeclarationRecord(localId).module;
  record.module = module ? requireDeclaration(module) : DeclarationId{};
  record.type = ctx_.types()->internFrontendType(resolvedType);
  if (!global && (!resolvedType->isLambda() || variable.getTypeAnnotation())) {
    record.lifetimes = getLifetimeContract(resolvedType, owner);
  }

  const auto id = requireDeclaration(localId);
  if (global && ctx_.declarationRegistry().getPersistentId(id)) {
    record.externalSymbol =
        ctx_.analysisSession().declarationRegistry.getLinkerSymbol(id,
                                                                    "global");
  }
  if (variable.isPrecompiled() || variable.isCExtern()) {
    record.definition = variable.isCExtern() ? DefinitionKind::Foreign
                                             : DefinitionKind::Imported;
    if (variable.isCExtern()) {
      record.externalSymbol = variable.getLinkName();
    }
    record.bundleHash =
        ctx_.declarationRegistry().getDeclarationRecord(localId).bundleHash;
  }
  return record;
}

void DeclarationAnalyzer::prepareVariableDeclaration(
    const ast::VariableCreationAST& variable,
    sun::types::TypePtr resolvedType) {
  if (type_analysis::mentionsTypeParameter(resolvedType)) {
    return;
  }
  const auto localId = ctx_.declarationRegistry().getDeclarationId(variable);
  if (ctx_.declarationRegistry().getDeclarationRecord(localId).getType()) {
    return;
  }
  auto record = resolveVariableRecord(variable, resolvedType);
  auto& canonical =
      ctx_.declarationRegistry()
          .getMutableDeclarationRecord<VariableDeclarationRecord>(localId);
  record.persistentId = canonical.persistentId;
  record.bundleHash = canonical.bundleHash;
  canonical = std::move(record);
}

bool DeclarationAnalyzer::isGlobalVariable(DeclarationId id) const {
  const auto owner = ctx_.declarationRegistry().getDeclarationRecord(id).owner;
  return !owner || ctx_.declarationRegistry().getSourceKind(owner) ==
                       DeclarationKind::Module;
}

}  // namespace sun::semantic_analysis
