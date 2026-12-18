#include "abi/exception_layout.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/prototype_ast.h"
#include "ast/using_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/call_analysis/method_signature_set.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/constants/constant_value.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/passes/import_traversal.h"
// declaration_collection_pass.cpp — The declaration pre-pass (see
// declaration_collection_pass.h)

#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/passes/declaration_collection_pass.h"
#include "semantic_analysis/prototype_facts.h"
#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/config.h"
#include "support/error.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/function_type.h"
#include "types/pointer_types.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::semantic_analysis::QualifiedName;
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

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {

using sun::semantic_analysis::methodVisibility;

/** Calculates bounded, trivially movable exception storage without owned
 * pointers. */
static std::pair<std::size_t, std::size_t> exceptionFieldLayout(
    const TypePtr& type, const sun::support::Position& location) {
  if (auto enumeration = std::dynamic_pointer_cast<sun::types::EnumType>(type);
      enumeration && !enumeration->hasPayload()) {
    return exceptionFieldLayout(enumeration->getUnderlyingType(), location);
  }
  if (auto array = std::dynamic_pointer_cast<sun::types::ArrayType>(type)) {
    if (array->isUnsized()) {
      logAndThrowError("Exception arrays must have fixed dimensions", location);
    }
    auto [size, alignment] =
        exceptionFieldLayout(array->getElementType(), location);
    for (auto dimension : array->getDimensions()) {
      if (dimension &&
          size > sun::abi::exceptions::payloadCapacity / dimension) {
        logAndThrowError("Exception payload exceeds the bounded capacity",
                         location);
      }
      size *= dimension;
    }
    return {size, alignment};
  }
  if (!(type->isIntegral() || type->isFloatingPoint() || type->isBool() ||
        type->isChar())) {
    logAndThrowError(
        "Exception payload fields must be scalar numbers, bool, char, or fixed "
        "arrays of them",
        location);
  }
  const std::size_t size =
      type->isBool() ? 1 : (type->isChar() ? 4 : type->numericBitWidth() / 8);
  return {size, size};
}

void DeclarationCollectionPass::run(BlockExprAST& block) {
  // Only hoist at module level (not inside function bodies where captures
  // and local variable ordering matter)
  if (!ctx_.isAtModuleLevel()) {
    return;
  }

  SemanticContext::DeclarationCollectionGuard collection(ctx_);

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

  // Collect nested modules in the scopes prepared by type registration.
  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    switch (expr->getType()) {
      case ASTNodeType::MODULE: {
        auto& nsDecl = static_cast<ModuleAST&>(*expr);
        ctx_.enterModuleScope(nsDecl.getName());
        run(const_cast<BlockExprAST&>(nsDecl.getBody()));
        ctx_.exitScope();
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
        ctx_.enterModuleScope(moonScope.getContentHash());
        run(const_cast<BlockExprAST&>(moonScope.getBody()));
        ctx_.exitScope();
        break;
      }
      default:
        break;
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
    if (classDef.isPartial() || classDef.isGeneric()) {
      continue;
    }
    QualifiedName qualifiedClass = ctx_.expressionFacts().name(classDef);
    if (ctx_.declarations().hasClassShape(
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
    registerClassShape(classDef, qualifiedClass, classType);
  }

  // Register functions (signatures only, no body analysis).
  // Types are now available for parameter/return type resolution.
  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    if (expr->getType() == ASTNodeType::VARIABLE_CREATION) {
      auto& variable = static_cast<VariableCreationAST&>(*expr);
      if (variable.isCExtern()) {
        collectExternVariable(variable);
      } else if (variable.isPrecompiled()) {
        registerPrecompiledModuleVariable(variable);
      }
      continue;
    }

    if (expr->getType() == ASTNodeType::FUNCTION) {
      collectFunctionSignature(static_cast<FunctionAST&>(*expr));
    }
  }
}

// Register a named, non-lambda function's signature (no body analysis) in
// the current scope. Templates were registered by TypeRegistrationPass.
void DeclarationCollectionPass::collectFunctionSignature(FunctionAST& func) {
  SemanticContext::SourceFileGuard sourceFile(ctx_, func.getSourceFileId());
  PrototypeAST& proto = const_cast<PrototypeAST&>(func.getProto());

  // Skip lambdas and anonymous functions
  if (proto.getName().empty()) {
    return;
  }

  // Generic and parameter-pack templates were registered before resolution.
  if (ctx_.state().prototypes.isTemplate(proto)) {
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
  if (func.isPrecompiled()) {
    sema_.builder().beginFunctionDeclarationConstruction(func, info);
  }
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

void DeclarationCollectionPass::registerNativeFunction(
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

void DeclarationCollectionPass::collectExternVariable(
    VariableCreationAST& varCreate) {
  if (!varCreate.hasTypeAnnotation()) {
    logAndThrowError("Extern variable '" + varCreate.getName() +
                         "' requires an explicit type",
                     varCreate.getLocation());
  }

  TypePtr type =
      sema_.typeResolver().typeAnnotationToType(*varCreate.getTypeAnnotation());
  QualifiedName qualified = ctx_.expressionFacts().name(varCreate);
  ctx_.expressionFacts().set(varCreate, type);

  auto found = ctx_.scope()->variables.find(varCreate.getName());
  if (found != ctx_.scope()->variables.end()) {
    if (!found->second.isCExtern || !found->second.type || !type ||
        !found->second.type->equals(*type)) {
      logAndThrowError("Conflicting declaration of extern variable '" +
                           varCreate.getName() + "'",
                       varCreate.getLocation());
    }
    return;
  }

  VariableInfo info{type, true, false, false};
  info.declarationId = ctx_.declarationRegistry().getDeclarationId(varCreate);
  info.visibility = varCreate.getVisibility();
  info.qualifiedName = qualified;
  info.isCExtern = true;
  ctx_.scope()->variables[varCreate.getName()] = info;
  ctx_.currentScope().declareModuleVariable(
      qualified, type, varCreate.getVisibility(), false, true,
      ctx_.declarationRegistry().getDeclarationId(varCreate));
}

void DeclarationCollectionPass::registerPrecompiledModuleVariable(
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
  ctx_.expressionFacts().set(varCreate, type);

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
  const std::string& name = varCreate.getName();
  VariableInfo info{type, true, false, false};
  info.declarationId = ctx_.declarationRegistry().getDeclarationId(varCreate);
  info.visibility = varCreate.getVisibility();
  info.isConst = varCreate.isConst();
  info.isCExtern = varCreate.isCExtern();
  info.qualifiedName = ctx_.expressionFacts().name(varCreate);
  ctx_.scope()->variables[name] = info;

  // The stub's qualified name is already scoped by content hash; it must be
  // the one registered, since that is the symbol the bundle defines.
  ctx_.currentScope().declareModuleVariable(
      ctx_.expressionFacts().name(varCreate), type, varCreate.getVisibility(),
      varCreate.isConst(), varCreate.isCExtern(),
      ctx_.declarationRegistry().getDeclarationId(varCreate));
  sema_.builder().constructVariable(varCreate, type);
}

void DeclarationCollectionPass::registerUsing(sun::ast::UsingAST& usingDecl) {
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

void DeclarationCollectionPass::registerClassShape(
    ClassDefinitionAST& classDef, const QualifiedName& qualifiedClass,
    std::shared_ptr<sun::types::ClassType> classType) {
  if (!ctx_.declarations().noteClassShape(
          ctx_.declarationRegistry().getDeclarationId(classDef))) {
    return;
  }

  // The class's declared lifetimes must be visible before any signature
  // that applies them ('ref Bus<'this>') resolves
  {
    std::vector<std::string> lifetimeNames;
    for (const auto& lp : classDef.getLifetimeParameters()) {
      lifetimeNames.push_back(lp.name);
    }
    classType->setLifetimeParams(std::move(lifetimeNames));
  }

  if (classDef.isException() && classDef.getExceptionParent()) {
    auto resolved = sema_.typeResolver().typeAnnotationToType(
        *classDef.getExceptionParent());
    if (!resolved->isClass() ||
        !static_cast<sun::types::ClassType*>(resolved.get())->isException()) {
      logAndThrowError("An exception can only extend another exception",
                       classDef.getLocation());
    }
    auto parent = std::static_pointer_cast<sun::types::ClassType>(resolved);
    for (auto ancestor = parent; ancestor;
         ancestor = ancestor->getExceptionParent()) {
      if (ancestor == classType) {
        logAndThrowError("Exception family inheritance cannot contain a cycle",
                         classDef.getLocation());
      }
    }
    const auto definition =
        ctx_.classDefinitions.find(parent->getDeclarationId());
    if (!parent->getFields().empty() ||
        (definition != ctx_.classDefinitions.end() &&
         !definition->second.node->getFields().empty())) {
      logAndThrowError(
          "The initial exception prototype requires parent families without "
          "fields",
          classDef.getLocation());
    }
    classType->setExceptionParent(parent);
  }
  // Fields
  for (const auto& field : classDef.getFields()) {
    if (classType->hasField(field.name)) {
      logAndThrowError("Field '" + field.name + "' already exists in class '" +
                           classDef.getName() + "'",
                       field.location);
    }
    TypePtr fieldType = sema_.typeResolver().typeAnnotationToType(field.type);

    if constexpr (sun::support::Config::FORBID_REF_FIELDS_IN_CLASSES) {
      if (fieldType && fieldType->isReference()) {
        logAndThrowError("Field '" + field.name + "' in class '" +
                             classDef.getName() + "' has reference type '" +
                             fieldType->toDisplayString() +
                             "'. References cannot be stored in class "
                             "fields. Use a pointer type or store a copy.",
                         field.location);
      }
    }

    if (classDef.isException()) {
      exceptionFieldLayout(fieldType, field.location);
    }
    checkPackedFieldType(classDef, field, fieldType);
    classType
        ->addField(field.name, fieldType,
                   ctx_.declarationRegistry()
                       .getDeclarationIdentity(field.declaration)
                       .id)
        .visibility = field.visibility;
  }

  // Implemented interfaces (fields inherited, implementation recorded)
  sema_.interfaces().inheritInterfaceFields(classDef, classType);

  if (classDef.isException()) {
    std::size_t bytes = 0;
    std::size_t maximumAlignment = 1;
    for (const auto& field : classType->getFields()) {
      auto [size, alignment] =
          exceptionFieldLayout(field.type, classDef.getLocation());
      bytes = (bytes + alignment - 1) / alignment * alignment + size;
      maximumAlignment = std::max(maximumAlignment, alignment);
    }
    bytes =
        (bytes + maximumAlignment - 1) / maximumAlignment * maximumAlignment;
    if (bytes > sun::abi::exceptions::payloadCapacity) {
      logAndThrowError("Exception payload exceeds the bounded capacity",
                       classDef.getLocation());
    }
  }

  // Method signatures ('this' resolves against the class being shaped)
  auto savedClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);
  MethodSignatureSet methodSignatures(ctx_, sema_.typeResolver());
  for (const auto& methodDecl : classDef.getMethods()) {
    FunctionInfo methodInfo =
        sema_.declarations().getFunctionInfo(*methodDecl.function);
    PrototypeAST& proto =
        const_cast<PrototypeAST&>(methodDecl.function->getProto());
    if (!methodSignatures.insert(proto, methodInfo.paramTypes)) {
      logAndThrowError(
          "Function '" + proto.getName() + "' is already defined in this scope",
          methodDecl.function->getLocation());
    }
    sema_.declarations().applyFunctionInfoToProto(proto, methodInfo);
    auto& method =
        classType->addMethod(proto.getName(), methodInfo.returnType,
                             methodInfo.paramTypes, methodDecl.isConstructor,
                             proto.getTypeParameterNames(), proto.canThrow());
    method.declarationId = ctx_.declarationRegistry().getDeclarationId(proto);
    if (proto.getName() == "deinit") {
      classType->deinitializer = method.declarationId;
    }
    method.visibility = methodVisibility(*methodDecl.function);
    method.isConst = methodDecl.isConst;
    method.isUnsafe = methodDecl.function->getProto().isUnsafeMethod();
    method.isSynthesizedConstructor =
        methodDecl.function->isSynthesizedConstructor();
  }
  ctx_.setCurrentClass(savedClass);
}

void DeclarationCollectionPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports) {
  forEachImportedBody(imports, ctx_,
                      [this](sun::ast::BlockExprAST& body) { run(body); });
}

}  // namespace sun::semantic_analysis::passes
