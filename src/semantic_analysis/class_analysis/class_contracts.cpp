/** Resolves concrete class layouts, member signatures, and interface
 * conformance. */
#include <algorithm>
#include <cstddef>
#include <memory>
#include <utility>

#include "abi/exception_layout.h"
#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/prototype_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/call_analysis/method_signature_set.h"
#include "semantic_analysis/class_analysis/class_analyzer.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/config.h"
#include "support/error.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"

using sun::ast::ClassDefinitionAST;
using sun::ast::PrototypeAST;
using sun::support::logAndThrowError;
using sun::types::TypePtr;

/** Owns class contract rules independently of declaration scheduling. */
namespace sun::semantic_analysis {

/** Calculate bounded exception storage for a field without owned pointers.
 * For example, a fixed array multiplies its element size by each dimension.
 * @param type Resolved exception field type to validate and measure.
 * @param location Source location used for invalid type or capacity
 * diagnostics.
 * @return Field size and alignment in bytes.
 */
static std::pair<std::size_t, std::size_t> calculateExceptionFieldLayout(
    const TypePtr& type, const sun::support::SourceLocation& location) {
  if (auto enumeration = std::dynamic_pointer_cast<sun::types::EnumType>(type);
      enumeration && !enumeration->hasPayload()) {
    return calculateExceptionFieldLayout(enumeration->getUnderlyingType(),
                                         location);
  }
  if (auto array = std::dynamic_pointer_cast<sun::types::ArrayType>(type)) {
    if (array->isUnsized()) {
      logAndThrowError("Exception arrays must have fixed dimensions", location);
    }
    auto [size, alignment] =
        calculateExceptionFieldLayout(array->getElementType(), location);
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

void ClassAnalyzer::resolveClassContract(ClassDefinitionAST& classDef) {
  auto classType = ctx_.types()->getClass(
      ctx_.declarationRegistry().getDeclarationId(classDef));
  registerClassShape(classDef, classType);
  if (!classDef.isPrecompiled()) {
    completeClassContract(classDef, classType);
  }
}

void ClassAnalyzer::registerClassShape(
    ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  auto& registry = ctx_.declarationRegistry();
  const auto declaration = registry.getDeclarationId(classDef);
  if (!registry.beginClassShapePreparation(declaration)) {
    return;
  }
  auto retainFailure = llvm::make_scope_exit(
      [&] { registry.failClassShapePreparation(declaration); });

  /** Expose declared lifetimes before resolving member annotations. */
  classType->setLifetimeParams(
      sun::ast::lifetimeParameterNames(classDef.getLifetimeParameters()));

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
      calculateExceptionFieldLayout(fieldType, field.location);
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
          calculateExceptionFieldLayout(field.type, classDef.getLocation());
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

  /** Retain the class context as the lexical definition scope of its methods. */
  SemanticContext::ScopeSwitchGuard methodDefinitionScope(ctx_, ctx_.scope());
  ctx_.enterClassScope(classType->getQualifiedName());
  for (const auto& method : classDef.getMethods()) {
    ctx_.state().prototypes.get(method.function->getProto()).definitionScope =
        ctx_.scope();
  }

  // Method signatures ('this' resolves against the class being shaped)
  auto savedClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);
  auto restoreClass =
      llvm::make_scope_exit([&] { ctx_.setCurrentClass(savedClass); });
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
      classType->setDeinitializer(method.declarationId);
    }
    method.visibility = methodVisibility(*methodDecl.function);
    method.isConst = methodDecl.isConst;
    method.isUnsafe = methodDecl.function->getProto().isUnsafeMethod();
    method.isSynthesizedConstructor =
        methodDecl.function->isSynthesizedConstructor();
  }
  registry.completeClassShapePreparation(declaration);
  retainFailure.release();
}

void ClassAnalyzer::completeClassContract(
    sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  const auto id = classType->getDeclarationId();
  if (preparedClassContracts_.contains(id)) {
    return;
  }
  SemanticContext::SourceFileGuard file(ctx_, classDef.getSourceFileId());
  SemanticContext::LocationGuard location(ctx_, classDef.getLocation());
  SemanticContext::ScopeSwitchGuard scope(ctx_, ctx_.scope());
  const auto previousClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);
  auto restoreClass =
      llvm::make_scope_exit([&] { ctx_.setCurrentClass(previousClass); });
  ctx_.enterClassScope(ctx_.expressionFacts().name(classDef));
  SemanticContext::LifetimeScopeGuard lifetimes(ctx_);
  for (const auto& lifetime : classDef.getLifetimeParameters()) {
    ctx_.declareLifetime(lifetime.name);
  }
  sema_.interfaces().validateInterfaceImplementation(classDef, classType);
  sema_.builder().constructClassDefinition(classType, &classDef);
  sema_.builder().completeClassContracts(id);
  preparedClassContracts_.insert(id);
}

}  // namespace sun::semantic_analysis
