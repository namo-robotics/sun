/** @file Prepares class declarations and checks their contracts and bodies. */
#include "semantic_analysis/class_analysis/class_analyzer.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "abi/exception_layout.h"
#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/prototype_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/call_analysis/method_signature_set.h"
#include "semantic_analysis/class_analysis/field_initialization.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declaration_rules.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/config.h"
#include "support/error.h"
#include "types/array_type.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/type.h"
#include "types/type_factory.h"

/** Prepares class declarations and checks their contracts and bodies. */
namespace sun::semantic_analysis {
using sun::ast::ClassDefinitionAST;
using sun::ast::PrototypeAST;
using sun::support::logAndThrowError;
using sun::types::TypePtr;
using sun::types::Types;

sun::ast::ClassDefinitionAST& ClassAnalyzer::resolvePartialClassTarget(
    const sun::ast::ClassDefinitionAST& partialClassAST) {
  DeclarationId classId;
  if (const auto type = ctx_.lookupClass(partialClassAST.getName())) {
    classId = type->getDeclarationId();
  } else if (const auto generic =
                 ctx_.lookupGenericClass(partialClassAST.getName())) {
    classId = generic;
  } else {
    logAndThrowError(
        "Cannot extend unknown class '" + partialClassAST.getName() + "'",
        partialClassAST.getLocation());
  }
  const auto& registry = ctx_.declarationRegistry();
  const auto& primary = registry.getDeclarationRecord(classId);
  const auto* syntax = ctx_.programInterface().getDeclarationSyntax(classId);
  if (primary.definition == DefinitionKind::Imported ||
      (syntax && syntax->isPrecompiled())) {
    logAndThrowError("Partial classes cannot extend imported class '" +
                         partialClassAST.getName() + "'",
                     partialClassAST.getLocation());
  }
  const auto& partial =
      registry.getDeclarationRecord(registry.getDeclarationId(partialClassAST));
  if (partial.module != primary.module) {
    logAndThrowError(
        "Partial class '" + partialClassAST.getName() +
            "' must be declared in the same module as its primary class",
        partialClassAST.getLocation());
  }
  auto* definition = dynamic_cast<const sun::ast::ClassDefinitionAST*>(syntax);
  if (!definition) {
    logAndThrowError("Partial class target has no source definition",
                     partialClassAST.getLocation());
  }
  if (definition->isException()) {
    logAndThrowError("Partial classes cannot extend exception declarations",
                     partialClassAST.getLocation());
  }
  return const_cast<sun::ast::ClassDefinitionAST&>(*definition);
}

void ClassAnalyzer::mergeSourcePartialClass(
    sun::ast::ClassDefinitionAST& extension) {
  if (!extension.isPartial() || extension.isPrecompiled()) {
    return;
  }
  if (mergedSourceExtensions_.contains(&extension)) {
    return;
  }

  auto& primaryClass = resolvePartialClassTarget(extension);
  const auto classDeclarationId =
      ctx_.declarationRegistry().getDeclarationId(primaryClass);

  appendExtensionMethods(primaryClass, extension);
  ctx_.expressionFacts().setTarget(extension, classDeclarationId);
  mergedSourceExtensions_.insert(&extension);
}

void ClassAnalyzer::analyzeClassDefinition(
    sun::ast::ClassDefinitionAST& classDef) {
  // Partial classes: add methods to the primary class.
  if (classDef.isPartial()) {
    analyzePartialClass(classDef);
    return;
  }

  const QualifiedName& qualifiedClass = ctx_.declarationNames().name(classDef);

  validateClassDeclaration(classDef);
  // Partial declarations may have added generic methods since registration.
  ctx_.declarationRegistry().setClassHasGenericMethods(
      ctx_.declarationRegistry().getDeclarationId(classDef),
      classDef.hasGenericMethods());

  if (classDef.isGeneric()) {
    ctx_.expressionFacts().setExpressionType(classDef, Types::Void());
    return;
  }

  const auto classType = registerClassType(classDef);
  resolveClassContract(classDef);
  /** Imported classes defer conformance checks until definition analysis. */
  if (classDef.isPrecompiled()) {
    completeClassContract(classDef, classType);
  }

  // Save old class context and set new one
  auto savedClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);

  // Member scopes descend from the class's declared parameter environment.
  AnalysisState::ScopeSwitchGuard parameters(
      ctx_, ctx_.programInterface().getDeclarationParameterScope(
                ctx_.declarationRegistry().getDeclarationId(classDef)));
  ctx_.enterClassScope(qualifiedClass);
  declareClassMethods(classDef, classType);
  analyzeClassMethods(classDef, classType);
  checkClassConstructors(classDef, classType);
  ctx_.exitScope();  // Class scope

  // Restore old class context
  ctx_.setCurrentClass(savedClass);

  // Set resolved type to the class type so codegen can get the qualified
  // name
  ctx_.expressionFacts().setExpressionType(classDef, classType);
  sema_.builder().constructClassDefinition(classType);
  sema_.builder().completeClassContracts(classType->getDeclarationId());
}

std::shared_ptr<sun::types::ClassType> ClassAnalyzer::registerClassType(
    sun::ast::ClassDefinitionAST& classDef) {
  const auto& qualifiedClass = ctx_.declarationNames().name(classDef);
  // Create the class type with the qualified name
  auto classType = ctx_.types()->bindClassName(
      ctx_.declarationRegistry().getDeclarationId(classDef), qualifiedClass);

  // Record language-level storage constraints before analyzing class members.
  classType->setException(classDef.isException());
  classType->setPacked(classDef.isPacked());
  classType->setAlignment(classDef.getAlignment());
  classType->setVisibility(classDef.getVisibility());
  classType->setLifetimeParams(
      sun::ast::lifetimeParameterNames(classDef.getLifetimeParameters()));

  return classType;
}

void ClassAnalyzer::validateClassDeclaration(
    const sun::ast::ClassDefinitionAST& classDef) {
  const auto& baseName = classDef.getName();
  ctx_.currentScope().registerTypeDeclaration(
      baseName, ctx_.declarationRegistry().getDeclarationId(classDef), "class",
      classDef.getLocation());

  // Validate class name
  validateNotReserved(classDef.getName(), "Class name", classDef.getLocation());

  // Validate field names and reject duplicates. Names alone are compared, so
  // this runs before the generic early-return below: a template's field types
  // have no meaning until a specialization substitutes them, but a repeated
  // name is wrong at the declaration either way.
  validateFieldNames(classDef.getFields(), "Field name",
                     "class '" + baseName + "'");

  // Validate method names
  for (const auto& methodDecl : classDef.getMethods()) {
    const std::string& methodName = methodDecl.function->getProto().getName();
    validateNotReserved(methodName, "Method name",
                        methodDecl.function->getLocation());
  }

  // Lifetime declarations must be distinct, and every lifetime a field
  // names must be the builtin 'this or declared on the class
  rejectDuplicateLifetimes(classDef.getLifetimeParameters(),
                           " on class '" + baseName + "'");
  {
    AnalysisState::ScopeSwitchGuard parameters(
        ctx_, ctx_.prepareProgramInterface().prepareDeclarationParameterScope(
                  ctx_.declarationRegistry().getDeclarationId(classDef)));
    for (const auto& field : classDef.getFields()) {
      sema_.declarations().checkAnnotationLifetimes(field.type, field.location);
    }
  }
}

void ClassAnalyzer::appendExtensionMethods(
    sun::ast::ClassDefinitionAST& primary,
    sun::ast::ClassDefinitionAST& extension) {
  for (const auto& method : extension.getMethods()) {
    const auto& methodName = method.function->getProto().getName();
    for (const auto& existing : primary.getMethods()) {
      if (existing.function->getProto().getName() == methodName) {
        logAndThrowError("Method '" + methodName +
                             "' already defined in class '" +
                             primary.getName() + "'",
                         method.function->getLocation());
      }
    }
  }
  for (auto& method : extension.getMutableMethods()) {
    primary.getMutableMethods().push_back(std::move(method));
  }
  extension.getMutableMethods().clear();
}

void ClassAnalyzer::declareClassMethods(
    sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  for (const auto& methodDecl : classDef.getMethods()) {
    const PrototypeAST& proto = methodDecl.function->getProto();
    std::string methodNameForScope = proto.getName();
    std::vector<TypePtr> methodParamTypes;
    methodParamTypes.push_back(classType);  // this parameter
    for (const auto& pt : ctx_.programInterface().getCallableParamTypes(
             ctx_.programInterface().declarationRegistry.getDeclarationId(
                 proto))) {
      methodParamTypes.push_back(pt);
    }
    TypePtr returnType =
        ctx_.programInterface().hasCallableReturnType(
            ctx_.programInterface().declarationRegistry.getDeclarationId(proto))
            ? ctx_.programInterface().getCallableReturnType(
                  ctx_.programInterface().declarationRegistry.getDeclarationId(
                      proto))
            : Types::Void();
    CallableInputs methodInfo{returnType, methodParamTypes, {}};
    methodInfo.declarationId =
        ctx_.declarationRegistry().getDeclarationId(proto);
    ctx_.currentScope().declareFunction(ctx_, methodNameForScope,
                                        methodInfo.declarationId,
                                        ctx_.currentLocation());
  }
}

void ClassAnalyzer::analyzeClassMethods(
    sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  const auto& prototypes = ctx_.prepareProgramInterface();
  for (const auto& methodDecl : classDef.getMethods()) {
    AnalysisState::DeclarationScopeGuard definitionScope(
        ctx_,
        ctx_.declarationRegistry().getDeclarationId(*methodDecl.function));
    const auto& proto = methodDecl.function->getProto();
    auto* member = classType->getMethodForArgs(
        proto.getName(),
        prototypes.getCallableParamTypes(
            prototypes.declarationRegistry.getDeclarationId(proto)));
    if (member && member->defaultImplementation) {
      if (proto.isGeneric()) {
        auto info =
            sema_.declarations().resolveCallableInputs(*methodDecl.function);
        sema_.builder().beginFunctionDeclarationConstruction(
            ctx_.declarationRegistry().getDeclarationId(*methodDecl.function));
        sema_.analyzeTemplateBody(*methodDecl.function);
      } else {
        sema_.bodies().analyzeMethodBody(*methodDecl.function, classType);
      }
    } else if (prototypes.isTemplate(proto)) {
      sema_.analyzeTemplateBody(*methodDecl.function);
    } else {
      sema_.builder().beginFunctionConstruction(*methodDecl.function);
      sema_.bodies().analyzeFunction(*methodDecl.function);
      sema_.builder().finishFunctionConstruction(*methodDecl.function);
    }
  }
}

void ClassAnalyzer::checkClassConstructors(
    const sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  // Check constructors after every method body is analyzed. The
  // walk follows constructor calls into helper bodies, and what it finds
  // there (a bound method reference, say) is only marked once the helper has
  // been analyzed. A precompiled class carries signatures without bodies; its
  // constructors were checked when the bundle was built.
  if (!classDef.isPrecompiled()) {
    for (const auto& methodDecl : classDef.getMethods()) {
      if (!methodDecl.isConstructor) {
        continue;
      }
      sun::semantic_analysis::checkFieldInitialization(
          ctx_.expressionFacts(), ctx_.prepareProgramInterface(),
          *methodDecl.function, *classType, classDef.getMethods(),
          [&](const sun::ast::MemberAssignmentAST& assignment,
              bool startsLife) {
            sema_.builder().constructFieldInitialization(assignment,
                                                         startsLife);
          });
    }
  }
}

void ClassAnalyzer::analyzePartialClass(
    sun::ast::ClassDefinitionAST& classDef) {
  const std::string& baseName = classDef.getName();
  if (mergedSourceExtensions_.contains(&classDef)) {
    ctx_.expressionFacts().setExpressionType(classDef, Types::Void());
    return;
  }

  auto& primaryClass = resolvePartialClassTarget(classDef);
  auto existingClass = ctx_.lookupClass(baseName);
  if (existingClass) {
    ctx_.expressionFacts().setTarget(classDef,
                                     existingClass->getDeclarationId());
    // Primary already analyzed — validate and merge methods now
    for (const auto& extMethod : classDef.getMethods()) {
      const std::string& methodName = extMethod.function->getProto().getName();
      if (existingClass->getMethod(methodName)) {
        logAndThrowError("Method '" + methodName +
                             "' already defined in class '" + baseName + "'",
                         extMethod.function->getLocation());
      }
    }

    // Register and analyze extension methods on the existing class
    auto savedClass = ctx_.getCurrentClass();
    ctx_.setCurrentClass(existingClass);

    // Extension methods retain the primary class's parameter environment.
    AnalysisState::ScopeSwitchGuard parameters(
        ctx_, ctx_.programInterface().getDeclarationParameterScope(
                  existingClass->getDeclarationId()));
    ctx_.enterClassScope(existingClass->getQualifiedName());

    for (const auto& method : classDef.getMethods()) {
      ctx_.prepareProgramInterface().registerDeclarationDefinitionScope(
          ctx_.declarationRegistry().getDeclarationId(*method.function),
          &ctx_.currentScope());
    }

    // Register all extension methods first
    for (const auto& methodDecl : classDef.getMethods()) {
      CallableInputs methodInfo =
          sema_.declarations().resolveCallableInputs(*methodDecl.function);
      PrototypeAST& proto =
          const_cast<PrototypeAST&>(methodDecl.function->getProto());

      auto& method = existingClass->addMethod(
          proto.getName(), methodInfo.returnType, methodInfo.paramTypes,
          methodDecl.isConstructor, proto.getTypeParameterNames(),
          proto.canThrow());
      method.declarationId = ctx_.declarationRegistry().getDeclarationId(proto);
      if (proto.getName() == "deinit") {
        existingClass->setDeinitializer(method.declarationId);
      }
      method.visibility = methodVisibility(*methodDecl.function);
      method.isConst = methodDecl.isConst;
      method.isUnsafe = methodDecl.function->getProto().isUnsafeMethod();
      sema_.builder().beginFunctionDeclarationConstruction(
          ctx_.declarationRegistry().getDeclarationId(*methodDecl.function));
      std::string methodNameForScope = proto.getName();
      std::vector<TypePtr> methodParamTypes;
      methodParamTypes.push_back(existingClass);
      for (const auto& pt : methodInfo.paramTypes) {
        methodParamTypes.push_back(pt);
      }
      methodInfo.paramTypes = std::move(methodParamTypes);
      ctx_.currentScope().declareFunction(ctx_, methodNameForScope,
                                          methodInfo.declarationId,
                                          ctx_.currentLocation());
    }

    analyzeClassMethods(classDef, existingClass);

    ctx_.exitScope();  // Class scope

    appendExtensionMethods(primaryClass, classDef);

    sema_.builder().constructClassDefinition(existingClass);
    sema_.builder().completeClassContracts(existingClass->getDeclarationId());
    ctx_.setCurrentClass(savedClass);
  } else {
    // Generic definitions receive their methods before specialization.
    mergeSourcePartialClass(classDef);
  }
  ctx_.expressionFacts().setExpressionType(classDef, Types::Void());
}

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
  if (!ctx_.prepareProgramInterface().beginClassShapePreparation(declaration)) {
    return;
  }
  auto retainFailure = llvm::make_scope_exit([&] {
    ctx_.prepareProgramInterface().failClassShapePreparation(declaration);
  });
  AnalysisState::ScopeSwitchGuard parameters(
      ctx_, ctx_.prepareProgramInterface().prepareDeclarationParameterScope(
                declaration));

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
    const auto* definition = dynamic_cast<const ast::ClassDefinitionAST*>(
        ctx_.programInterface().getDeclarationSyntax(
            parent->getDeclarationId()));
    if (!parent->getFields().empty() ||
        (definition && !definition->getFields().empty())) {
      logAndThrowError(
          "The initial exception prototype requires parent families without "
          "fields",
          classDef.getLocation());
    }
    classType->setExceptionParent(parent);
  }
  // Fields
  for (const auto& field : classDef.getFields()) {
    ctx_.prepareProgramInterface().registerDeclarationDefinitionScope(
        ctx_.declarationRegistry().getDeclarationId(field.declaration),
        &ctx_.currentScope());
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
        ->addField(
            field.name, fieldType,
            ctx_.declarationRegistry().getDeclarationId(field.declaration))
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

  /** Retain the class context as the lexical definition scope of its methods.
   */
  AnalysisState::ScopeSwitchGuard methodDefinitionScope(ctx_,
                                                        &ctx_.currentScope());
  ctx_.enterClassScope(classType->getQualifiedName());
  for (const auto& method : classDef.getMethods()) {
    ctx_.prepareProgramInterface().registerDeclarationDefinitionScope(
        ctx_.declarationRegistry().getDeclarationId(*method.function),
        &ctx_.currentScope());
  }

  // Method signatures ('this' resolves against the class being shaped)
  auto savedClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);
  auto restoreClass =
      llvm::make_scope_exit([&] { ctx_.setCurrentClass(savedClass); });
  MethodSignatureSet methodSignatures(ctx_, sema_.typeResolver());
  for (const auto& methodDecl : classDef.getMethods()) {
    CallableInputs methodInfo =
        sema_.declarations().resolveCallableInputs(*methodDecl.function);
    PrototypeAST& proto =
        const_cast<PrototypeAST&>(methodDecl.function->getProto());
    if (!methodSignatures.insert(proto, methodInfo.paramTypes)) {
      logAndThrowError(
          "Function '" + proto.getName() + "' is already defined in this scope",
          methodDecl.function->getLocation());
    }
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
  ctx_.prepareProgramInterface().completeClassShapePreparation(declaration);
  retainFailure.release();
}

void ClassAnalyzer::completeClassContract(
    sun::ast::ClassDefinitionAST& classDef,
    const std::shared_ptr<sun::types::ClassType>& classType) {
  const auto id = classType->getDeclarationId();
  if (preparedClassContracts_.contains(id)) {
    return;
  }
  AnalysisState::SourceFileGuard file(ctx_, classDef.getSourceFileId());
  AnalysisState::LocationGuard location(ctx_, classDef.getLocation());
  AnalysisState::ScopeSwitchGuard scope(ctx_, &ctx_.currentScope());
  const auto previousClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(classType);
  auto restoreClass =
      llvm::make_scope_exit([&] { ctx_.setCurrentClass(previousClass); });
  AnalysisState::ScopeSwitchGuard parameters(
      ctx_, ctx_.programInterface().getDeclarationParameterScope(id));
  ctx_.enterClassScope(ctx_.declarationNames().name(classDef));
  sema_.interfaces().validateInterfaceImplementation(classDef, classType);
  // Inherited defaults can add generic methods while completing the contract.
  ctx_.declarationRegistry().setClassHasGenericMethods(
      id, classDef.hasGenericMethods());
  sema_.builder().constructClassDefinition(classType, &classDef);
  sema_.builder().completeClassContracts(id);
  preparedClassContracts_.insert(id);
}

}  // namespace sun::semantic_analysis
