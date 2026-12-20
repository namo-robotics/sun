#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/prototype_ast.h"
#include "ast/type_annotation.h"
#include "ast/type_constraint.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/call_analysis/method_signature_set.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "semantic_analysis/type_registry.h"
#include "support/timing/timing_stage.h"
// generic_specializer.cpp — Monomorphization (see generic_specializer.h)

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "semantic_analysis/class_analysis/field_initialization.h"
#include "semantic_analysis/generic_analysis/generic_specializer.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/config.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/type.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::semantic_analysis::SpecializationKey;
using sun::types::ClassType;
using sun::types::InterfaceType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::ClassDefinitionAST;
using sun::ast::FunctionAST;
using sun::ast::PrototypeAST;
using sun::ast::typeParameterNames;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::types::EnumType;
using sun::types::Type;

using sun::semantic_analysis::formatFunctionSignature;
using sun::semantic_analysis::methodVisibility;
using sun::semantic_analysis::type_analysis::anyMentionsTypeParameter;
using sun::semantic_analysis::type_analysis::mentionsTypeParameter;
using sun::types::isAssignableTo;
using sun::types::unwrapRef;

/** Keeps constraint pairing helpers local to specialization. */
namespace {
/** Borrows a constrained parameter, its supplied argument, and its constraint.
 */
struct ConstrainedTypeArgument {
  const sun::ast::TypeParameter& parameter;
  const TypePtr& argument;
  const sun::ast::TypeConstraint& constraint;
};

/**
 * Pair constrained parameters with non-null supplied arguments in declaration
 * order. The returned entries borrow the inputs, which must outlive them.
 * Arity validation remains the caller's responsibility.
 */
std::vector<ConstrainedTypeArgument> constrainedTypeArguments(
    const std::vector<sun::ast::TypeParameter>& parameters,
    const std::vector<TypePtr>& arguments) {
  std::vector<ConstrainedTypeArgument> result;
  for (size_t i = 0; i < parameters.size() && i < arguments.size(); ++i) {
    if (parameters[i].constraint && arguments[i]) {
      result.push_back(
          {parameters[i], arguments[i], *parameters[i].constraint});
    }
  }
  return result;
}
}  // namespace

void GenericSpecializer::checkTypeParameterConstraints(
    const std::vector<sun::ast::TypeParameter>& typeParams,
    const std::vector<TypePtr>& typeArgs, const std::string& what,
    const std::string& name, std::optional<SourceLocation> loc) {
  const auto constrainedArguments =
      constrainedTypeArguments(typeParams, typeArgs);
  if (constrainedArguments.empty()) {
    return;
  }
  SemanticContext::ScopeSwitchGuard bindings(ctx_, ctx_.scope());
  ctx_.enterTypeParamScope(typeParameterNames(typeParams), typeArgs);
  for (const auto& [parameter, arg, constraint] : constrainedArguments) {
    TypePtr requirement =
        constraint.typeArguments.empty()
            ? sema_.typeResolver().typeAnnotationToType(
                  constraint.toAnnotation())
            : sema_.typeResolver().resolveConstraintInterface(constraint);
    if (mentionsTypeParameter(arg)) {
      continue;
    }
    if (!constraint.typeArguments.empty() &&
        mentionsTypeParameter(requirement)) {
      continue;
    }
    if (type_analysis::satisfies(arg, requirement)) {
      continue;
    }

    // Resolving a field such as Server<Concrete> can check this constraint
    // before Concrete's implemented interfaces have been recorded.
    auto valueType = unwrapRef(arg);
    if (valueType && valueType->isClass() && requirement->isInterface()) {
      sema_.interfaces().ensureClassInterfaces(
          static_cast<const ClassType&>(*valueType).getDeclarationId());
      if (type_analysis::satisfies(arg, requirement)) {
        continue;
      }
    }

    // Point at the constraint itself when it carries a span; a declaration
    // parsed from a bundle has none, so fall back to the caller's location.
    std::optional<SourceLocation> at =
        constraint.span.endOffset.has_value()
            ? std::optional<SourceLocation>(constraint.span)
            : loc;
    logAndThrowError("type argument '" + arg->toDisplayString() +
                         "' does not satisfy constraint '" +
                         constraint.toString() + "' on type parameter '" +
                         parameter.name + "' of " + what + " '" + name + "'",
                     at);
  }
}

// -------------------------------------------------------------------

const GenericClassInfo* GenericSpecializer::lookupGenericClassOf(
    const ClassType& specialized) const {
  return ctx_.lookupGenericClass(
      specialized.sourceDeclaration(ctx_.state().declarationRegistry));
}

// Scope a class's template was declared in: for a specialization, the
// generic's; for a plain class with generic methods, its own registration
// (hasGenericMethods() registers a GenericClassInfo too). nullptr if unknown.
SemanticScope* GenericSpecializer::classDefinitionScope(
    const ClassType& classType) const {
  const GenericClassInfo* info = lookupGenericClassOf(classType);
  return info ? SemanticContext::definitionScopeOf(*info) : nullptr;
}

// Instantiate a generic class with specific type arguments
std::shared_ptr<ClassType> GenericSpecializer::instantiateGenericClass(
    const std::string& baseName, const std::vector<TypePtr>& typeArgs) {
  auto* genericClassInfo = ctx_.lookupGenericClass(baseName);
  if (!genericClassInfo || !genericClassInfo->AST) {
    logAndThrowError("Unknown generic class '" + baseName + "'");
  }
  return instantiateGenericClass(*genericClassInfo, typeArgs);
}

std::shared_ptr<ClassType> GenericSpecializer::instantiateGenericClass(
    const GenericClassInfo& info, const std::vector<TypePtr>& typeArgs) {
  const GenericClassInfo* genericClassInfo = &info;
  const std::string& baseName = info.qualifiedName.baseName;

  /**
   * The template's members, interfaces and bodies are analyzed in the scope
   * the template was declared in, wherever this instantiation was requested
   * from: names resolve as they do at the definition site (transitive
   * dependencies of its module included) and access control sees the
   * template's own module.
   */
  SemanticContext::ScopeSwitchGuard definitionScope(
      ctx_, SemanticContext::definitionScopeOf(*genericClassInfo));
  SemanticContext::SourceFileGuard definitionFile(
      ctx_, genericClassInfo->AST->getSourceFileId());

  // Verify type argument count matches
  if (typeArgs.size() != genericClassInfo->typeParameters.size()) {
    logAndThrowError("Generic class '" + baseName + "' expects " +
                     std::to_string(genericClassInfo->typeParameters.size()) +
                     " type arguments, got " + std::to_string(typeArgs.size()));
  }
  checkTypeParameterConstraints(genericClassInfo->typeParameters, typeArgs,
                                "generic class", baseName);

  const auto& specializedQName = genericClassInfo->qualifiedName;

  // Resolve members of shapes such as Vec<Sample<T>> for template signatures.
  // Only concrete specializations may have their bodies checked and emitted.
  const bool abstractShape = anyMentionsTypeParameter(typeArgs);

  SpecializationKey key{
      ctx_.declarationRegistry().getDeclarationId(*(genericClassInfo->AST)),
      {},
      typeArgs,
      std::nullopt};
  if (auto existingId = ctx_.types()->findSpecialization(key)) {
    auto existing = ctx_.types()->getClass(existingId);
    const auto& instances = ctx_.state().classes.instances(
        ctx_.declarationRegistry().getDeclarationId(*(genericClassInfo->AST)));
    if (auto found = instances.find(existingId); found != instances.end()) {
      sema_.builder().constructClassDefinition(existing, found->second.get());
      sema_.builder().completeClassContracts(existing->getDeclarationId());
    }
    return existing;
  }
  auto instanceId = ctx_.types()->specialize(key);
  ctx_.state().resolvingSpecializations.insert(instanceId);
  auto finishSignature = llvm::make_scope_exit(
      [&] { ctx_.state().resolvingSpecializations.erase(instanceId); });
  const bool compiledShape =
      !abstractShape && genericClassInfo->AST->isPrecompiled() &&
      genericClassInfo->AST->hasCompiledSpecialization(
          sun::semantic_analysis::PersistentDeclarationId::fromDeclaration(
              instanceId, ctx_.state().declarationRegistry)
              .encoding());
  auto specializedClass = ctx_.types()->getSpecializedClass(
      instanceId, specializedQName, genericClassInfo->qualifiedName, typeArgs);

  specializedClass->setLifetimeParams(sun::ast::lifetimeParameterNames(
      genericClassInfo->AST->getLifetimeParameters()));

  // Push a scope for class-level type parameter bindings
  ctx_.enterClassScope(specializedQName);
  ctx_.currentScope().declareTypeParameters(
      typeParameterNames(genericClassInfo->typeParameters), typeArgs);

  // Layout is a property of the generic definition, so every specialization
  // inherits its packing and explicit alignment requirements.
  specializedClass->setPacked(genericClassInfo->AST->isPacked());
  specializedClass->setAlignment(genericClassInfo->AST->getAlignment());
  specializedClass->setVisibility(genericClassInfo->AST->getVisibility());

  // Add fields with substituted types (skip if type already exists or already
  // has fields from a previous instantiation in another scope)
  if (specializedClass->getFields().empty()) {
    for (const auto& field : genericClassInfo->AST->getFields()) {
      auto fieldType = sema_.typeResolver().typeAnnotationToType(field.type);
      // Checked per specialization: whether a type argument is packable is
      // only knowable once T is substituted
      checkPackedFieldType(*genericClassInfo->AST, field, fieldType);
      auto id = ctx_.state().declarationRegistry.registerDeclaration(
          DeclarationKind::Field, field.name, instanceId,
          ctx_.state()
              .declarationRegistry.getDeclarationRecord(instanceId)
              .module,
          {},
          ctx_.declarationRegistry()
              .getDeclarationIdentity(field.declaration)
              .id);
      specializedClass->addField(field.name, fieldType, id).visibility =
          field.visibility;
    }
  }

  // Handle implemented interfaces from the generic class definition
  // Substitute type parameters and add to the specialized class
  std::vector<sun::ast::ImplementedInterfaceAST> interfacesClone;
  for (const auto& ifaceRef :
       genericClassInfo->AST->getImplementedInterfaces()) {
    auto interfaceType = sema_.interfaces().resolveImplementedInterface(
        *genericClassInfo->AST, ifaceRef);

    if (interfaceType) {
      specializedClass->addImplementedInterface(*interfaceType);
    }

    // Clone interface reference for specialized AST
    sun::ast::ImplementedInterfaceAST ifaceClone;
    ifaceClone.name = ifaceRef.name;
    ifaceClone.location = ifaceRef.location;
    ifaceClone.declarationPersistentId = ifaceRef.declarationPersistentId;
    for (const auto& ta : ifaceRef.typeArguments) {
      ifaceClone.typeArguments.push_back(ta);
    }
    interfacesClone.push_back(std::move(ifaceClone));
  }

  // Save old class context and set new one for method analysis
  auto savedClass = ctx_.getCurrentClass();
  ctx_.setCurrentClass(specializedClass);

  // Clone fields for specialized AST (TypeAnnotation as-is - codegen uses
  // ClassType for resolved types)
  std::vector<sun::ast::ClassFieldDecl> fieldsClone;
  for (const auto& field : genericClassInfo->AST->getFields()) {
    fieldsClone.push_back(
        {field.name, field.type, field.location, field.visibility, field.doc,
         field.initializer && !compiledShape ? field.initializer->clone()
                                             : nullptr});
  }

  for (size_t i = 0; i < fieldsClone.size(); ++i) {
    auto& field = fieldsClone[i];
    ctx_.declarationRegistry().getDeclarationIdentity(field.declaration).id =
        specializedClass->getField(field.name)->declarationId;
    ctx_.declarationRegistry()
        .getDeclarationIdentity(field.declaration)
        .session = ctx_.state().declarationRegistry.getSessionIdentity();
  }

  // Clone methods for specialized AST - each specialization gets its own
  // method ASTs so resolved types don't conflict between specializations
  std::vector<sun::ast::ClassMethodDecl> methodsClone;
  for (const auto& methodDecl : genericClassInfo->AST->getMethods()) {
    sun::ast::ClassMethodDecl methodClone;
    if (compiledShape &&
        !ctx_.state().prototypes.isTemplate(methodDecl.function->getProto())) {
      // Preserve the callable shape without copying or analyzing its body.
      const auto& original = *methodDecl.function;
      methodClone.function =
          std::make_unique<FunctionAST>(original.getProto().clone(), nullptr);
      methodClone.function->setPrecompiled(true);
      methodClone.function->setVisibility(original.getVisibility());
      methodClone.function->setLocation(original.getLocation());
      methodClone.function->inheritSourceFile(original.getSourceFileId());
      methodClone.function->setSynthesizedConstructor(
          original.isSynthesizedConstructor());
    } else {
      auto funcClone = methodDecl.function->clone();
      methodClone.function.reset(
          static_cast<FunctionAST*>(funcClone.release()));
    }
    methodClone.isConstructor = methodDecl.isConstructor;
    methodClone.isConst = methodDecl.isConst;
    methodsClone.push_back(std::move(methodClone));
  }

  // Cloning drops analysis metadata. Name the generated methods before
  // resolving signatures, using the specialized class as their scope.
  auto methodScope = specializedQName.scopePath;
  methodScope.push_back(specializedQName.baseName);
  for (size_t i = 0; i < methodsClone.size(); ++i) {
    sema_.prepareGenerated(
        *methodsClone[i].function, methodScope, instanceId,
        genericClassInfo->AST->getMethods()[i].function.get());
  }

  // PASS 1: Register all methods first (so methods can call each other)
  MethodSignatureSet methodSignatures(ctx_, sema_.typeResolver());
  for (size_t i = 0; i < methodsClone.size(); ++i) {
    const auto& methodClone = methodsClone[i];
    const auto& proto = methodClone.function->getProto();

    // Resolve class bindings while retaining declared method parameters.
    auto signature =
        sema_.declarations().getFunctionInfo(*methodClone.function);
    TypePtr returnType = signature.returnType;
    std::vector<TypePtr> paramTypes = std::move(signature.paramTypes);
    if (!methodSignatures.insert(proto, paramTypes)) {
      logAndThrowError(
          "Function '" + proto.getName() + "' is already defined in this scope",
          methodClone.function->getLocation());
    }

    // Attach the resolved method to this concrete class.
    auto& method = specializedClass->addMethod(
        proto.getName(), returnType, paramTypes, methodClone.isConstructor,
        proto.getTypeParameterNames(), proto.canThrow());
    method.declarationId = ctx_.declarationRegistry().getDeclarationId(proto);
    if (proto.getName() == "deinit") {
      specializedClass->setDeinitializer(method.declarationId);
    }
    method.visibility = methodVisibility(*methodClone.function);
    method.isConst = methodClone.isConst;
    method.isUnsafe = methodClone.function->getProto().isUnsafeMethod();
    method.isSynthesizedConstructor =
        methodClone.function->isSynthesizedConstructor();

    // Update the cloned method's prototype with resolved types
    PrototypeAST& clonedProto =
        const_cast<PrototypeAST&>(methodClone.function->getProto());
    ctx_.expressionFacts().setName(clonedProto, signature.qualifiedName);
    ctx_.state().prototypes.get(clonedProto).setResolvedParamTypes(paramTypes);
    ctx_.state().prototypes.get(clonedProto).setResolvedReturnType(returnType);

    // Retain class-level type bindings for method-body analysis, such as
    // T -> f32 when resolving _store<T> inside Vec<f32>.
    std::vector<std::pair<std::string, TypePtr>> bindings;
    for (size_t i = 0;
         i < genericClassInfo->typeParameters.size() && i < typeArgs.size();
         ++i) {
      bindings.emplace_back(genericClassInfo->typeParameters[i].name,
                            typeArgs[i]);
    }
    ctx_.state()
        .prototypes.get(clonedProto)
        .setTypeBindings(std::move(bindings));

    // Register the method by its source name (skip if type already
    // exists)
    std::string methodNameForScope = proto.getName();

    // For methods, add 'this' as first parameter type
    std::vector<TypePtr> methodParamTypes;
    methodParamTypes.push_back(specializedClass);  // this parameter
    for (const auto& pt : paramTypes) {
      methodParamTypes.push_back(pt);
    }
    FunctionInfo methodInfo{returnType, methodParamTypes, {}};
    methodInfo.declarationId =
        ctx_.declarationRegistry().getDeclarationId(proto);
    ctx_.currentScope().declareFunction(methodNameForScope, methodInfo,
                                        ctx_.currentLocation());
  }

  sun::semantic_analysis::DeclarationIdentity identity;
  identity.id = instanceId;
  identity.session = ctx_.state().declarationRegistry.getSessionIdentity();
  for (auto source : ctx_.declarationRegistry()
                         .getDeclarationIdentity(*(genericClassInfo->AST))
                         .lifetimeParameters) {
    const auto& parameter =
        ctx_.state().declarationRegistry.getDeclarationRecord(source);
    identity.lifetimeParameters.push_back(
        ctx_.state().declarationRegistry.registerDeclaration(
            DeclarationKind::LifetimeParameter, parameter.name, instanceId,
            ctx_.state()
                .declarationRegistry.getDeclarationRecord(instanceId)
                .module,
            {}, source));
  }

  // Compiled shapes need local signatures, but their bodies and constructor
  // checks were completed when the bundle was built.
  bool needsPass2 = !genericClassInfo->typeParameters.empty();
  if (compiledShape ||
      (genericClassInfo->AST->isPrecompiled() && !needsPass2)) {
    // Create specialized AST even for precompiled classes
    auto specializedAST = std::make_shared<ClassDefinitionAST>(
        baseName, std::vector<sun::ast::TypeParameter>{},
        std::move(interfacesClone), std::move(fieldsClone),
        std::move(methodsClone), genericClassInfo->AST->isPrecompiled());
    ctx_.declarationRegistry().getDeclarationIdentity(*(specializedAST)) =
        identity;
    specializedAST->setLifetimeParameters(
        genericClassInfo->AST->getLifetimeParameters());
    specializedAST->setIsPacked(genericClassInfo->AST->isPacked());
    specializedAST->setAlignment(genericClassInfo->AST->getAlignment());
    specializedAST->setVisibility(genericClassInfo->AST->getVisibility());

    // Keep instantiated syntax in this analysis session until its body is
    // resolved.
    if (!abstractShape) {
      ctx_.state().classes.retain(
          ctx_.declarationRegistry().getDeclarationId(*(genericClassInfo->AST)),
          instanceId, specializedAST);
    }

    // Imported instances still need local requirement-to-method identities.
    sema_.interfaces().validateInterfaceImplementation(*specializedAST,
                                                       specializedClass);
    ctx_.state().resolvingSpecializations.erase(instanceId);
    sema_.builder().constructClassDefinition(specializedClass,
                                             specializedAST.get());
    sema_.builder().completeClassContracts(
        specializedClass->getDeclarationId());

    // Restore old class context
    ctx_.setCurrentClass(savedClass);
    ctx_.exitScope();
    return specializedClass;
  }

  // Create the specialized ClassDefinitionAST with the cloned methods (bodies
  // analyzed below, through this AST).
  // Note: Specializations are NOT precompiled - even if the generic class
  // came from a precompiled .moon file, new specializations with user-defined
  // type args (e.g., Unique<Point>) need codegen since they don't exist in
  // the library bitcode.
  auto specializedAST = std::make_shared<ClassDefinitionAST>(
      baseName, std::vector<sun::ast::TypeParameter>{},  // empty - no longer
                                                         // generic
      std::move(interfacesClone), std::move(fieldsClone),
      std::move(methodsClone),  // cloned methods
      false);                   // NOT precompiled - needs codegen
  ctx_.declarationRegistry().getDeclarationIdentity(*(specializedAST)) =
      identity;
  // Lifetime declarations are erased from specialization keys but stay on
  // specialized syntax so construction can publish each class's contracts.
  specializedAST->setLifetimeParameters(
      genericClassInfo->AST->getLifetimeParameters());
  specializedAST->setIsPacked(genericClassInfo->AST->isPacked());
  specializedAST->setAlignment(genericClassInfo->AST->getAlignment());
  specializedAST->setVisibility(genericClassInfo->AST->getVisibility());
  specializedAST->setLocation(genericClassInfo->AST->getLocation());
  specializedAST->inheritSourceFile(genericClassInfo->AST->getSourceFileId());

  // Interface conformance is checked per specialization (signatures are
  // only known once T is substituted)
  sema_.interfaces().validateInterfaceImplementation(*specializedAST,
                                                     specializedClass);
  ctx_.state().resolvingSpecializations.erase(instanceId);

  // Keep instantiated syntax in this analysis session until its body is
  // resolved.
  if (!abstractShape) {
    ctx_.state().classes.retain(
        ctx_.declarationRegistry().getDeclarationId(*(genericClassInfo->AST)),
        instanceId, specializedAST);
  }

  // An abstract shape's bodies are never checked here. Only its members are
  // wanted, and those are in place by now; the bodies are checked when a real
  // specialization is made, which is also the only version anyone emits.
  // Checking them here would mean checking them against a type argument that
  // is not a type — `Thread<_return_type_of<F>>` names what F returns, which
  // nothing can answer until F is known.
  if (abstractShape) {
    ctx_.setCurrentClass(savedClass);
    ctx_.exitScope();
    return specializedClass;
  }

  sema_.builder().constructClassDefinition(specializedClass,
                                           specializedAST.get());
  sema_.builder().completeClassContracts(specializedClass->getDeclarationId());
  for (const auto& method : specializedAST->getMethods()) {
    const auto& proto = method.function->getProto();
    FunctionInfo signature{
        ctx_.state().prototypes.get(proto).getResolvedReturnType(),
        ctx_.state().prototypes.get(proto).getResolvedParamTypes(),
        {}};
    signature.declarationId =
        ctx_.declarationRegistry().getDeclarationId(*(method.function));
    signature.canThrow = proto.canThrow();
    sema_.builder().beginFunctionDeclarationConstruction(*method.function,
                                                         signature);
  }
  pendingBodies_.push_back({ctx_.scope(), specializedClass, specializedAST});

  // Restore old class context
  ctx_.setCurrentClass(savedClass);

  // Pop the class-level type parameter scope
  ctx_.exitScope();

  // Remove from "being instantiated" set now that we're done

  return specializedClass;
}

void GenericSpecializer::analyzePendingBodies() {
  support::TimingStage timing(
      support::timing_stages::SemanticAnalyzeSpecializationBodies);
  try {
    while (!pendingBodies_.empty()) {
      const auto next = std::find_if(
          pendingBodies_.begin(), pendingBodies_.end(),
          [&](const auto& candidate) {
            return std::visit(
                [&](const auto& syntax) {
                  return sema_.builder().needsSemanticBody(
                      ctx_.declarationRegistry().getDeclarationId(*syntax));
                },
                candidate.ast);
          });
      if (next == pendingBodies_.end()) {
        break;
      }
      auto job = std::move(*next);
      pendingBodies_.erase(next);
      SemanticContext::ScopeSwitchGuard scope(ctx_, job.scope);

      /** Restore the caller's class even if a queued body throws. */
      struct ClassGuard {
        SemanticContext& context;
        std::shared_ptr<ClassType> saved;

        /** Retain the caller's class while checking a prepared body. */
        explicit ClassGuard(SemanticContext& ctx)
            : context(ctx), saved(ctx.getCurrentClass()) {}

        /** Restore the caller's class after body checking. */
        ~ClassGuard() { context.setCurrentClass(saved); }
      } restoreClass(ctx_);

      ctx_.setCurrentClass(job.ownerClass);
      std::visit(
          [&](const auto& ast) {
            SemanticContext::SourceFileGuard sourceFile(ctx_,
                                                        ast->getSourceFileId());
            /** Select the body handler for the owned syntax node. */
            using AST = typename std::decay_t<decltype(ast)>::element_type;
            if constexpr (std::is_same_v<AST, ClassDefinitionAST>) {
              analyzeClassBody(*ast, job.ownerClass);
            } else {
              const auto owner =
                  ctx_.state()
                      .declarationRegistry
                      .getDeclarationRecord(
                          ctx_.declarationRegistry().getDeclarationId(*(ast)))
                      .owner;
              if (owner && ctx_.state().declarationRegistry.getSourceKind(
                               owner) == DeclarationKind::Interface) {
                sema_.analyzeTemplateBody(*ast);
              } else {
                analyzeCallableBody(*ast, job.ownerClass, job.isMethod);
              }
            }
          },
          job.ast);
    }
  } catch (...) {
    discardPendingBodies();
    throw;
  }
}

void GenericSpecializer::analyzeClassBody(
    ClassDefinitionAST& ast, std::shared_ptr<ClassType> classType) {
  for (auto& method : ast.getMutableMethods()) {
    if (method.function->getProto().isGeneric()) {
      continue;
    }
    const auto& proto = method.function->getProto();
    std::vector<std::string> names;
    std::vector<TypePtr> arguments;
    for (const auto& [name, argument] :
         ctx_.state().prototypes.get(proto).getTypeBindings()) {
      names.push_back(name);
      arguments.push_back(argument);
    }
    SemanticContext::ScopeSwitchGuard definitionScope(ctx_, ctx_.scope());
    auto* member = classType->getMethodForArgs(
        proto.getName(),
        ctx_.state().prototypes.get(proto).getResolvedParamTypes());
    if (member && member->defaultImplementation) {
      auto module = ctx_.state()
                        .declarationRegistry
                        .getDeclarationRecord(member->defaultImplementation)
                        .module;
      ctx_.enterScope(module ? *ctx_.lookupModuleScope(module)
                             : ctx_.rootScope());
    }
    sema_.bodies().analyzeMethodWithBindings(*method.function, classType, names,
                                             arguments);
  }
  for (const auto& method : ast.getMethods()) {
    if (!method.isConstructor || method.function->getProto().isGeneric()) {
      continue;
    }
    checkFieldInitialization(
        ctx_.expressionFacts(), ctx_.state().prototypes, *method.function,
        *classType, ast.getMethods(),
        [&](const sun::ast::MemberAssignmentAST& assignment, bool startsLife) {
          sema_.builder().constructFieldInitialization(assignment, startsLife);
        });
  }
  sema_.builder().constructClassDefinition(classType, &ast);
  sema_.builder().completeClassContracts(classType->getDeclarationId());
}

void GenericSpecializer::analyzeCallableBody(
    FunctionAST& ast, std::shared_ptr<ClassType> classType, bool isMethod) {
  sema_.requireBodyAnalysisAllowed(ast);
  const auto& proto = ast.getProto();
  const auto& paramTypes =
      ctx_.state().prototypes.get(proto).getResolvedParamTypes();
  auto returnType = ctx_.state().prototypes.get(proto).getResolvedReturnType();
  FunctionInfo signature{returnType, paramTypes, {}};
  signature.declarationId = ctx_.declarationRegistry().getDeclarationId(ast);
  signature.canThrow = proto.canThrow();
  sema_.builder().beginFunctionDeclarationConstruction(ast, signature);
  if (proto.isConstMethod()) {
    returnType = sema_.typeResolver().createConstView(returnType);
  }
  ctx_.enterFunctionScope(
      formatFunctionSignature(ctx_.expressionFacts().name(proto).display(),
                              paramTypes),
      ctx_.expressionFacts().name(proto), proto.canThrow(), returnType,
      /*isGenericSpecialization=*/true);
  declareVariadicPack(proto);
  if (isMethod) {
    ctx_.currentScope().declareVariable("this", classType, true,
                                        proto.isConstMethod(),
                                        sema_.builder().semanticReceiver(ast));
  }
  for (size_t i = 0; i < proto.getArgs().size(); ++i) {
    ctx_.currentScope().declareVariable(
        proto.getArgs()[i].first, paramTypes[i], true, false,
        ctx_.declarationRegistry().getDeclarationIdentity(proto).parameters.at(
            i));
  }
  for (const auto& capture : ctx_.state().prototypes.get(proto).getCaptures()) {
    ctx_.currentScope().declareVariable(capture.name, capture.type, false,
                                        capture.isConst, capture.declarationId);
  }
  sema_.builder().beginFunctionConstruction(ast);
  sema_.bodies().analyzeBlock(
      const_cast<sun::ast::BlockExprAST&>(ast.getBody()));
  sema_.builder().finishFunctionConstruction(ast);
  ctx_.exitScope();
}

// -------------------------------------------------------------------
// Value packs
// -------------------------------------------------------------------

void GenericSpecializer::declareVariadicPack(const PrototypeAST& proto) {
  if (!proto.hasVariadicParam()) {
    return;
  }
  auto* fnScope = ctx_.currentFunctionScope();
  if (!fnScope) {
    return;
  }

  const sun::ast::VariadicParam& pack = proto.getVariadicParam();
  const auto& types =
      ctx_.state().prototypes.get(proto).getResolvedVariadicTypes();

  // The pack itself, so `args...` in the body can be expanded into concrete
  // typed arguments. Recorded even when empty — an empty pack expands to no
  // arguments, which is different from having no pack. ctx_.exitScope() drops
  // it.
  fnScope->variadicParam = {pack.name, types};

  // Its elements, under the names codegen gives the parameters. The expansion
  // rewrites `args...` into references to exactly these.
  for (size_t i = 0; i < types.size(); ++i) {
    ctx_.currentScope().declareVariable(pack.elementName(i), types[i], true,
                                        false,
                                        ctx_.declarationRegistry()
                                            .getDeclarationIdentity(proto)
                                            .variadicParameters.at(i));
  }
}

void GenericSpecializer::applyVariadicParamTypes(
    PrototypeAST& clonedProto, const PrototypeAST& proto,
    const std::vector<TypePtr>& variadicArgTypes,
    std::optional<SourceLocation> loc) {
  // The pack's arity and element types come from the call, which is what lets
  // one `create<Point>` site select init(i32) and another init(i32, i32).
  ctx_.state()
      .prototypes.get(clonedProto)
      .setResolvedVariadicTypes(variadicArgTypes);

  // A bare `args...` takes whatever the call passes. Anything other than
  // `_params_of<T>` is recorded and left unchecked.
  if (!proto.hasVariadicTypeAnnotation()) {
    return;
  }
  const sun::ast::TypeAnnotation& annot = proto.getVariadicTypeAnnotation();
  if (annot.baseName != "_params_of" || annot.typeArguments.empty()) {
    return;
  }

  TypePtr target =
      sema_.typeResolver().typeAnnotationToType(*annot.typeArguments[0]);
  if (!target) {
    return;
  }

  const std::string got =
      "(" + sun::types::formatTypeList(variadicArgTypes) + ")";

  // Preserve the selected constructor's reference parameters. Treating them
  // as value arguments would move their sources into temporary pack storage.
  if (target->isClass()) {
    auto* targetClass = static_cast<ClassType*>(target.get());
    const auto* constructor =
        targetClass->getMethodForArgs("init", variadicArgTypes);
    if (targetClass->getMethod("init") && !constructor) {
      logAndThrowError("No matching constructor for '" +
                           target->toDisplayString() + "' with arguments " +
                           got,
                       loc);
    }
    if (constructor) {
      ctx_.state()
          .prototypes.get(clonedProto)
          .setResolvedVariadicTypes(constructor->paramTypes);
    }
    return;
  }

  // `_params_of<F>` for a lambda or named-function value: the parameters it
  // takes. There is only one parameter list, so a mismatch is an error
  // rather than a failed overload match.
  const std::vector<TypePtr>* params = nullptr;
  if (target->isLambda()) {
    params =
        &static_cast<sun::types::LambdaType*>(target.get())->getParamTypes();
  } else if (target->isFunction()) {
    params =
        &static_cast<sun::types::FunctionType*>(target.get())->getParamTypes();
  }
  if (params) {
    bool matches = params->size() == variadicArgTypes.size();
    for (size_t i = 0; matches && i < params->size(); ++i) {
      matches = isAssignableTo(variadicArgTypes[i], (*params)[i]);
    }
    if (!matches) {
      logAndThrowError("Pack '" + proto.getVariadicParamName() +
                           "' fills the parameters of " +
                           target->toDisplayString() + ", which takes (" +
                           sun::types::formatTypeList(*params) + "); got " +
                           got,
                       loc);
    }
    ctx_.state().prototypes.get(clonedProto).setResolvedVariadicTypes(*params);
  }
}

// -------------------------------------------------------------------
// Generic function support
// -------------------------------------------------------------------

// Type-argument inference for calls lives in generic_type_arguments.cpp.

SpecializedFunctionInfo GenericSpecializer::requireGenericSpecialization(
    const GenericFunctionInfo& genericInfo,
    const std::vector<TypePtr>& typeArgs, const std::string& displayName,
    std::optional<SourceLocation> loc,
    const std::optional<std::vector<TypePtr>>& variadicArgTypes) {
  auto specialized =
      instantiateGenericFunction(genericInfo, typeArgs, variadicArgTypes);
  if (!specialized) {
    logAndThrowError("Failed to instantiate generic function '" + displayName +
                         "' with the given type arguments",
                     loc);
  }
  return *specialized;
}

std::optional<SpecializedFunctionInfo>
GenericSpecializer::instantiateGenericFunction(
    const GenericFunctionInfo& genericInfo,
    const std::vector<TypePtr>& typeArgs,
    const std::optional<std::vector<TypePtr>>& variadicArgTypes) {
  const FunctionAST* genericFunc = genericInfo.AST;
  if (!genericFunc) {
    return std::nullopt;
  }
  const PrototypeAST& proto = genericFunc->getProto();

  // A callable needs concrete arguments before its body can be queued.
  if (anyMentionsTypeParameter(typeArgs)) {
    return std::nullopt;
  }

  // A pack's arity and types come from the actual call arguments. Without
  // them (nullopt, e.g. from type inference) there is nothing to specialize
  // yet; the call-site trigger supplies them and does the real work.
  if (proto.hasVariadicParam() && !variadicArgTypes) {
    return std::nullopt;
  }

  // Inside a template body the arguments are still type parameters; the real
  // specialization is made when the enclosing generic gets concrete types.
  if (variadicArgTypes && anyMentionsTypeParameter(*variadicArgTypes)) {
    return std::nullopt;
  }

  std::vector<std::string> typeParams = proto.getTypeParameterNames();
  const std::string funcName = genericInfo.qualifiedName.empty()
                                   ? proto.getName()
                                   : genericInfo.qualifiedName.display();
  const auto& specializedName = genericInfo.qualifiedName;

  SpecializationKey key{ctx_.declarationRegistry().getDeclarationId(proto),
                        {},
                        typeArgs,
                        variadicArgTypes};
  auto instanceId = ctx_.types()->specialize(key);
  ctx_.state().resolvingSpecializations.insert(instanceId);
  auto finishSignature = llvm::make_scope_exit(
      [&] { ctx_.state().resolvingSpecializations.erase(instanceId); });
  // Check cache first
  auto cacheIt = specializedFunctionCache_.find(instanceId);
  if (cacheIt != specializedFunctionCache_.end()) {
    if (cacheIt->second.specializedAST) {
      sema_.builder().beginFunctionDeclarationConstruction(
          *cacheIt->second.specializedAST, cacheIt->second.asFunctionInfo());
    }
    return cacheIt->second;
  }

  // Verify type argument count
  if (typeArgs.size() != typeParams.size()) {
    logAndThrowError("Generic function '" + funcName + "' expects " +
                     std::to_string(typeParams.size()) +
                     " type arguments, got " + std::to_string(typeArgs.size()));
  }

  // Enter scope and bind type parameters
  // Analyze the body in the scope the template was declared in (a module,
  // or the enclosing specialized function for nested generics — that is
  // where its captures and outer type bindings live)
  SemanticContext::ScopeSwitchGuard definitionScope(
      ctx_, SemanticContext::definitionScopeOf(genericInfo));
  SemanticContext::SourceFileGuard definitionFile(
      ctx_, genericInfo.AST->getSourceFileId());
  checkTypeParameterConstraints(proto.getTypeParameters(), typeArgs,
                                "generic function", funcName,
                                proto.getLocation());
  ctx_.enterTypeParamScope(typeParams, typeArgs);

  // Substitute parameter types
  std::vector<TypePtr> paramTypes;
  for (const auto& [argName, argType] : proto.getArgs()) {
    TypePtr paramType = sema_.typeResolver().typeAnnotationToType(argType);

    // Generic functions follow the same ownership rules as ordinary functions.
    if (sun::support::Config::REQUIRE_REF_FOR_COMPOUND_PARAMS && paramType &&
        sun::types::typeMovesOnRead(paramType)) {
      logAndThrowError("Parameter '" + argName + "' has compound type '" +
                           paramType->toDisplayString() +
                           "' which cannot be passed by value. Use 'ref " +
                           paramType->toDisplayString() + "' instead.",
                       genericFunc->getLocation());
    }

    paramTypes.push_back(paramType);
  }

  // Substitute return type
  TypePtr returnType;
  if (proto.hasReturnType()) {
    returnType =
        sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
  } else {
    returnType = Types::Void();
  }

  // Substitute capture types (field-by-field rebuild; keep byRef intact)
  std::vector<sun::semantic_analysis::Capture> substitutedCaptures;
  for (const auto& cap : ctx_.state().prototypes.get(proto).getCaptures()) {
    sun::semantic_analysis::Capture subCap = cap;
    subCap.type = sema_.typeResolver().substituteTypeParameters(cap.type);
    substitutedCaptures.push_back(subCap);
  }

  // Clone the function AST and re-analyze with type parameter bindings
  SpecializedFunctionInfo result;
  result.declarationId = instanceId;
  result.qualifiedName = specializedName;
  result.returnType = returnType;
  result.paramTypes = paramTypes;
  if (variadicArgTypes) {
    result.paramTypes.insert(result.paramTypes.end(), variadicArgTypes->begin(),
                             variadicArgTypes->end());
  }
  result.captures = substitutedCaptures;
  if (genericFunc->hasBody()) {
    // Clone the entire function AST
    auto cloned = genericFunc->clone();
    auto clonedFunc = std::shared_ptr<FunctionAST>(
        static_cast<FunctionAST*>(cloned.release()));

    // Update the prototype for the specialized function:
    // - Preserve the written name
    // - Clear type parameters so it's no longer treated as generic
    // - Set resolved types so codegen can use them directly
    // - Store type bindings for nested generic call resolution
    PrototypeAST& clonedProto =
        const_cast<PrototypeAST&>(clonedFunc->getProto());
    // Name the emitted function and its nested declarations. The prototype's
    // plain name stays the one written in the source.
    ctx_.expressionFacts().setName(clonedProto, specializedName);

    // Build and store type parameter bindings (e.g., T -> i32)
    // These are used by codegen to resolve nested generic calls
    std::vector<std::pair<std::string, TypePtr>> bindings;
    for (size_t i = 0; i < typeParams.size() && i < typeArgs.size(); ++i) {
      bindings.emplace_back(typeParams[i], typeArgs[i]);
    }
    ctx_.state()
        .prototypes.get(clonedProto)
        .setTypeBindings(std::move(bindings));

    clonedProto.clearTypeParameters();
    ctx_.state().prototypes.get(clonedProto).setResolvedParamTypes(paramTypes);
    ctx_.state().prototypes.get(clonedProto).setResolvedReturnType(returnType);
    ctx_.state().prototypes.get(clonedProto).setCaptures(substitutedCaptures);

    if (variadicArgTypes) {
      applyVariadicParamTypes(clonedProto, proto, *variadicArgTypes,
                              genericFunc->getLocation());
      result.paramTypes = paramTypes;
      const auto& pack =
          ctx_.state().prototypes.get(clonedProto).getResolvedVariadicTypes();
      result.paramTypes.insert(result.paramTypes.end(), pack.begin(),
                               pack.end());
    }

    // Clear resolved types for fresh analysis
    ctx_.expressionFacts().clearTree(*clonedFunc);
    ctx_.declarationRegistry().setDeclarationId(*(clonedFunc), instanceId);
    ctx_.declarationRegistry().getDeclarationIdentity(*(clonedFunc)).session =
        ctx_.state().declarationRegistry.getSessionIdentity();
    sema_.prepareGenerated(*clonedFunc, {}, genericFunc);

    // Publish the prepared callable before recursion can request it again.
    clonedFunc->setPrecompiled(false);
    result.specializedAST = clonedFunc;
    ctx_.state().functions.retain(
        ctx_.declarationRegistry().getDeclarationId(*(genericFunc)), instanceId,
        clonedFunc);
    specializedFunctionCache_.emplace(instanceId, result);
    sema_.builder().beginFunctionDeclarationConstruction(
        *clonedFunc, result.asFunctionInfo());

    // A nested function may borrow its definition's receiver, but a free
    // function must never inherit the class of the caller requesting it.
    std::shared_ptr<ClassType> enclosingClass;
    if (const auto* receiver = ctx_.currentScope().lookupVariable("this")) {
      auto receiverType = unwrapRef(receiver->type);
      if (receiverType && receiverType->isClass()) {
        enclosingClass = std::static_pointer_cast<ClassType>(receiverType);
      }
    }
    pendingBodies_.push_back({ctx_.scope(), enclosingClass, clonedFunc});
  }

  ctx_.exitScope();  // type parameter scope

  if (!genericFunc->hasBody()) {
    specializedFunctionCache_.emplace(instanceId, result);
  }
  return result;
}

// -------------------------------------------------------------------
// Generic method instantiation
// -------------------------------------------------------------------

// Find the generic method's FunctionAST on a class by name. Resolves the class
// definition (specialized AST when available, else the generic definition) and
// returns the first generic method matching `methodName`, or nullptr.
FunctionAST* GenericSpecializer::findGenericMethodAST(
    const ClassType* classType, const std::string& methodName) {
  if (!classType) {
    return nullptr;
  }

  const ClassDefinitionAST* classDef = nullptr;
  // Resolve methods in the concrete class syntax retained by this session.
  if (classType->isSpecialized()) {
    auto* genericInfo = lookupGenericClassOf(*classType);
    if (genericInfo && genericInfo->AST) {
      auto specAST = ctx_.state().classes.find(
          ctx_.declarationRegistry().getDeclarationId(*(genericInfo->AST)),
          classType->getDeclarationId());
      classDef = specAST ? specAST.get() : genericInfo->AST;
    }
  } else {
    // Plain classes can also declare generic methods.
    auto* genericInfo = lookupGenericClassOf(*classType);
    if (genericInfo) {
      classDef = genericInfo->AST;
    }
  }

  if (!classDef) {
    classDef = dynamic_cast<const ClassDefinitionAST*>(
        ctx_.state()
            .declarationRegistry
            .getSourceDeclaration(classType->getDeclarationId())
            .astNode);
  }
  if (!classDef) {
    return nullptr;
  }

  for (const auto& methodDecl : classDef->getMethods()) {
    if (methodDecl.function->getProto().getName() == methodName &&
        methodDecl.function->getProto().isGeneric()) {
      return methodDecl.function.get();
    }
  }
  return nullptr;
}

std::shared_ptr<FunctionAST> GenericSpecializer::instantiateGenericMethod(
    std::shared_ptr<ClassType> classType, const std::string& methodName,
    const std::vector<TypePtr>& methodTypeArgs,
    const std::optional<std::vector<TypePtr>>& variadicArgTypes) {
  if (!classType || methodName.empty() || methodTypeArgs.empty()) {
    return nullptr;
  }

  // Inside a generic template body (analyzed with T bound to itself), the type
  // args are still type parameters; a real specialization is created when the
  // enclosing generic is instantiated with concrete types.
  if (anyMentionsTypeParameter(methodTypeArgs) ||
      (variadicArgTypes && anyMentionsTypeParameter(*variadicArgTypes))) {
    return nullptr;
  }

  // Preserve the source name; the specialization key identifies arguments.
  const auto specializedName =
      classType->getQualifiedName().memberNamed(methodName);

  // Find the method's FunctionAST from the class definition
  FunctionAST* genericMethodAST =
      findGenericMethodAST(classType.get(), methodName);
  if (!genericMethodAST) {
    return nullptr;  // Generic method not found
  }

  const PrototypeAST& proto = genericMethodAST->getProto();
  const auto& methodTypeParams = proto.getTypeParameters();

  // A variadic method's arity/types come from the actual call arguments. If we
  // weren't given them (nullopt, e.g. invoked from type inference), defer: the
  // call-site trigger will specialize with the real variadic arg types.
  if (proto.hasVariadicParam() && !variadicArgTypes) {
    return nullptr;
  }

  if (methodTypeArgs.size() != methodTypeParams.size()) {
    logAndThrowError(
        "Type argument count mismatch for generic method " + methodName,
        genericMethodAST->getLocation());
    return nullptr;
  }

  SpecializationKey key{ctx_.declarationRegistry().getDeclarationId(proto),
                        classType->getDeclarationId(), methodTypeArgs,
                        variadicArgTypes};
  auto instanceId = ctx_.types()->specialize(key);
  ctx_.state().resolvingSpecializations.insert(instanceId);
  auto finishSignature = llvm::make_scope_exit(
      [&] { ctx_.state().resolvingSpecializations.erase(instanceId); });
  auto cacheIt = specializedFunctionCache_.find(instanceId);
  if (cacheIt != specializedFunctionCache_.end()) {
    return cacheIt->second.specializedAST;
  }

  // Set up scopes for type substitution:
  // 1. Class-level type parameters (if specialized generic class)
  // 2. Method-level type parameters

  std::vector<std::string> allTypeParams;
  std::vector<TypePtr> allTypeArgs;

  // Collect class-level type parameter bindings for specialized generic classes
  if (classType->isSpecialized()) {
    auto* genericInfo = lookupGenericClassOf(*classType);
    if (genericInfo) {
      std::vector<std::string> classTypeParams =
          typeParameterNames(genericInfo->typeParameters);
      const auto& classTypeArgs = classType->getTypeArguments();
      for (size_t i = 0; i < classTypeParams.size() && i < classTypeArgs.size();
           ++i) {
        allTypeParams.push_back(classTypeParams[i]);
        allTypeArgs.push_back(classTypeArgs[i]);
      }
    }
  }

  // A cloned interface default retains its interface's concrete bindings.
  for (const auto& [name, argument] :
       ctx_.state().prototypes.get(proto).getTypeBindings()) {
    allTypeParams.push_back(name);
    allTypeArgs.push_back(argument);
  }

  // Add method-level type parameter bindings
  for (size_t i = 0; i < methodTypeParams.size(); ++i) {
    allTypeParams.push_back(methodTypeParams[i].name);
    allTypeArgs.push_back(methodTypeArgs[i]);
  }

  /**
   * Enter scope and add all type bindings, inside the class's definition
   * scope so the body resolves names as written at the definition site
   */
  SemanticContext::ScopeSwitchGuard definitionScope(
      ctx_, classDefinitionScope(*classType));
  SemanticContext::SourceFileGuard definitionFile(
      ctx_, genericMethodAST->getSourceFileId());
  ctx_.enterTypeParamScope(allTypeParams, allTypeArgs);
  checkTypeParameterConstraints(methodTypeParams, methodTypeArgs,
                                "generic method", methodName,
                                genericMethodAST->getLocation());

  // Substitute types in parameters
  std::vector<TypePtr> paramTypes;
  for (const auto& [argName, argType] : proto.getArgs()) {
    paramTypes.push_back(sema_.typeResolver().typeAnnotationToType(argType));
  }

  // Substitute return type
  TypePtr returnType =
      proto.hasReturnType()
          ? sema_.typeResolver().typeAnnotationToType(*proto.getReturnType())
          : Types::Void();

  // Clone the function AST for specialization
  // clone() returns unique_ptr<ExprAST>, so cast to FunctionAST
  auto cloned = genericMethodAST->clone();
  auto clonedFunc =
      std::shared_ptr<FunctionAST>(static_cast<FunctionAST*>(cloned.release()));

  PrototypeAST& clonedProto = const_cast<PrototypeAST&>(clonedFunc->getProto());

  // Name the specialization here, where it is made; call sites copy this name
  // rather than spelling one of their own.
  ctx_.expressionFacts().setName(clonedProto, specializedName);

  // Store type bindings on the prototype
  std::vector<std::pair<std::string, TypePtr>> bindings;
  for (size_t i = 0; i < allTypeParams.size(); ++i) {
    bindings.emplace_back(allTypeParams[i], allTypeArgs[i]);
  }
  ctx_.state().prototypes.get(clonedProto).setTypeBindings(std::move(bindings));

  // Clear type parameters (this is no longer a generic method)
  clonedProto.clearTypeParameters();

  // Store resolved types on prototype for codegen
  ctx_.state().prototypes.get(clonedProto).setResolvedParamTypes(paramTypes);
  ctx_.state().prototypes.get(clonedProto).setResolvedReturnType(returnType);

  if (proto.hasVariadicParam() && variadicArgTypes) {
    applyVariadicParamTypes(clonedProto, proto, *variadicArgTypes,
                            genericMethodAST->getLocation());
  }

  // Clear any stale resolved types from previous specializations
  ctx_.expressionFacts().clearTree(*clonedFunc);
  ctx_.declarationRegistry().setDeclarationId(*(clonedFunc), instanceId);
  ctx_.declarationRegistry().getDeclarationIdentity(*(clonedFunc)).session =
      ctx_.state().declarationRegistry.getSessionIdentity();
  sema_.prepareGenerated(*clonedFunc, {}, genericMethodAST);

  // Recursive calls must see this same prototype and its prepared binders.
  clonedFunc->setPrecompiled(false);
  SpecializedFunctionInfo result;
  result.declarationId = instanceId;
  result.qualifiedName = specializedName;
  result.returnType = returnType;
  result.paramTypes = paramTypes;
  if (variadicArgTypes) {
    const auto& pack =
        ctx_.state().prototypes.get(clonedProto).getResolvedVariadicTypes();
    result.paramTypes.insert(result.paramTypes.end(), pack.begin(), pack.end());
  }
  result.specializedAST = clonedFunc;
  ctx_.state().functions.retain(
      ctx_.declarationRegistry().getDeclarationId(*(genericMethodAST)),
      instanceId, clonedFunc);
  specializedFunctionCache_.emplace(instanceId, result);
  sema_.builder().beginFunctionDeclarationConstruction(*clonedFunc,
                                                       result.asFunctionInfo());

  if (clonedFunc->hasBody()) {
    pendingBodies_.push_back({ctx_.scope(), classType, clonedFunc, true});
  }
  ctx_.exitScope();  // type parameter scope

  return clonedFunc;
}

using sun::semantic_analysis::methodVisibility;

// -------------------------------------------------------------------
// Interface support
// -------------------------------------------------------------------

// -------------------------------------------------------------------
// Generic interface support
// -------------------------------------------------------------------

std::shared_ptr<InterfaceType> GenericSpecializer::instantiateGenericInterface(
    const std::string& baseName, const std::vector<TypePtr>& typeArgs) {
  auto* info = ctx_.lookupGenericInterface(baseName);
  if (!info) {
    logAndThrowError("Unknown generic interface '" + baseName + "'");
  }
  return instantiateGenericInterface(*info, typeArgs);
}

std::shared_ptr<InterfaceType> GenericSpecializer::instantiateGenericInterface(
    const GenericInterfaceInfo& info, const std::vector<TypePtr>& typeArgs) {
  const auto* genericInfo = &info;
  if (!genericInfo->AST) {
    logAndThrowError("Generic interface has no declaration");
  }
  const auto baseName = genericInfo->qualifiedName.display();

  // Verify type argument count matches
  if (typeArgs.size() != genericInfo->typeParameters.size()) {
    logAndThrowError("Generic interface '" + baseName + "' expects " +
                     std::to_string(genericInfo->typeParameters.size()) +
                     " type arguments, got " + std::to_string(typeArgs.size()));
  }
  {
    SemanticContext::ScopeSwitchGuard definitionScope(
        ctx_, SemanticContext::definitionScopeOf(*genericInfo));
    SemanticContext::SourceFileGuard definitionFile(
        ctx_, genericInfo->AST->getSourceFileId());
    checkTypeParameterConstraints(genericInfo->typeParameters, typeArgs,
                                  "generic interface", baseName);
  }

  SpecializationKey key{
      ctx_.declarationRegistry().getDeclarationId(*(genericInfo->AST)),
      {},
      typeArgs,
      std::nullopt};
  if (auto existingId = ctx_.types()->findSpecialization(key)) {
    auto existing = ctx_.types()->getInterface(existingId);

    sema_.builder().constructInterfaceDefinition(existing, *genericInfo->AST);
    return existing;
  }
  auto instanceId = ctx_.types()->specialize(key);
  ctx_.state().resolvingSpecializations.insert(instanceId);
  auto finishSignature = llvm::make_scope_exit(
      [&] { ctx_.state().resolvingSpecializations.erase(instanceId); });
  auto name = genericInfo->qualifiedName;
  auto specializedInterface = ctx_.types()->getSpecializedInterface(
      instanceId, name, genericInfo->qualifiedName, typeArgs);

  specializedInterface->setVisibility(genericInfo->AST->getVisibility());
  specializedInterface->setLifetimeParams(sun::ast::lifetimeParameterNames(
      genericInfo->AST->getLifetimeParameters()));

  {
    /**
     * Member annotations resolve in the interface's definition scope; the
     * result is registered in the requesting scope below
     */
    SemanticContext::ScopeSwitchGuard definitionScope(
        ctx_, SemanticContext::definitionScopeOf(*genericInfo));
    SemanticContext::SourceFileGuard definitionFile(
        ctx_, genericInfo->AST->getSourceFileId());
    // Push a scope for type parameter bindings
    ctx_.enterTypeParamScope(typeParameterNames(genericInfo->typeParameters),
                             typeArgs);

    // Add fields with substituted types
    for (const auto& field : genericInfo->AST->getFields()) {
      auto fieldType = sema_.typeResolver().typeAnnotationToType(field.type);
      auto id = ctx_.state().declarationRegistry.registerDeclaration(
          DeclarationKind::Field, field.name, instanceId,
          ctx_.state()
              .declarationRegistry.getDeclarationRecord(instanceId)
              .module,
          {},
          ctx_.declarationRegistry()
              .getDeclarationIdentity(field.declaration)
              .id);
      specializedInterface->addField(field.name, fieldType, id).visibility =
          field.visibility;
    }

    // Add methods with substituted types
    for (const auto& methodDecl : genericInfo->AST->getMethods()) {
      const PrototypeAST& proto = methodDecl.function->getProto();

      auto& declarations = ctx_.state().declarationRegistry;
      auto methodId = declarations.registerDeclaration(
          DeclarationKind::Function, proto.getName(), instanceId,
          declarations.getDeclarationRecord(instanceId).module, {},
          ctx_.declarationRegistry().getDeclarationId(proto));
      SemanticContext::ScopeSwitchGuard methodScope(ctx_, ctx_.scope());
      std::vector<TypePtr> methodArguments;
      for (size_t i = 0; i < proto.getTypeParameters().size(); ++i) {
        const auto& parameter = proto.getTypeParameters()[i];
        auto binder = declarations.registerDeclaration(
            DeclarationKind::TypeParameter, parameter.name, methodId,
            declarations.getDeclarationRecord(instanceId).module, {},
            ctx_.declarationRegistry()
                .getDeclarationIdentity(proto)
                .typeParameters.at(i));
        methodArguments.push_back(sun::semantic_analysis::makeTypeParameter(
            parameter, declarations, binder));
      }
      ctx_.enterTypeParamScope(proto.getTypeParameterNames(), methodArguments);

      // Get return type with substitution
      TypePtr returnType;
      if (proto.getReturnType()) {
        returnType =
            sema_.typeResolver().typeAnnotationToType(*proto.getReturnType());
      } else {
        returnType = Types::Void();
      }

      // Get parameter types with substitution
      std::vector<TypePtr> paramTypes;
      for (const auto& [argName, argType] : proto.getArgs()) {
        paramTypes.push_back(
            sema_.typeResolver().typeAnnotationToType(argType));
      }

      // Add method to interface type (preserve method-level generic type
      // parameters)
      auto& method = specializedInterface->addMethod(
          proto.getName(), returnType, paramTypes, methodDecl.hasDefaultImpl,
          proto.getTypeParameterNames());
      method.declarationId = methodId;
      method.genericArguments = methodArguments;
      for (const auto& parameter : proto.getTypeParameters()) {
        method.genericConstraints.push_back(
            parameter.constraint ? sema_.typeResolver().typeAnnotationToType(
                                       parameter.constraint->toAnnotation())
                                 : nullptr);
      }
      method.visibility = methodVisibility(*methodDecl.function);
      method.isConst = methodDecl.isConst;
      method.isUnsafe = methodDecl.function->getProto().isUnsafeMethod();
      method.canThrow = methodDecl.function->getProto().canThrow();
    }

    sema_.interfaces().mergeInterfaceParent(*specializedInterface,
                                            *genericInfo->AST);
    if (!mentionsTypeParameter(specializedInterface)) {
      auto receiverId = ctx_.state().declarationRegistry.registerDeclaration(
          DeclarationKind::Class, "__interface_receiver", instanceId,
          ctx_.state()
              .declarationRegistry.getDeclarationRecord(instanceId)
              .module,
          {}, instanceId, "interface-receiver");
      auto receiver = ctx_.types()->getClass(receiverId);
      for (const auto& field : specializedInterface->getFields()) {
        receiver->addField(field.name, field.type, field.declarationId)
            .visibility = field.visibility;
      }
      for (const auto& member : specializedInterface->getMethods()) {
        auto& method = receiver->addMethod(member.name, member.returnType,
                                           member.paramTypes, false,
                                           member.typeParameters);
        method.declarationId = member.declarationId;
        method.visibility = member.visibility;
        method.isConst = member.isConst;
        method.isUnsafe = member.isUnsafe;
        method.canThrow = member.canThrow;
      }
      for (const auto& declaration : genericInfo->AST->getMethods()) {
        const auto& original = *declaration.function;
        const sun::types::InterfaceMethod* member = nullptr;
        for (const auto& candidate : specializedInterface->getMethods()) {
          if (ctx_.state()
                  .declarationRegistry
                  .getSourceDeclaration(candidate.declarationId)
                  .origin ==
              ctx_.declarationRegistry().getDeclarationId(original)) {
            member = &candidate;
            break;
          }
        }
        if (!member) {
          continue;
        }
        auto clone = original.clone();
        auto function = std::shared_ptr<FunctionAST>(
            static_cast<FunctionAST*>(clone.release()));
        ctx_.expressionFacts().clearTree(*function);
        ctx_.declarationRegistry().setDeclarationId(*(function),
                                                    member->declarationId);
        ctx_.declarationRegistry().getDeclarationIdentity(*(function)).session =
            ctx_.state().declarationRegistry.getSessionIdentity();
        sema_.prepareGenerated(*function, instanceId, &original);
        ctx_.state().declarationRegistry.bindAstNode(member->declarationId,
                                                     function.get());
        auto& proto = const_cast<PrototypeAST&>(function->getProto());
        ctx_.expressionFacts().setName(
            proto, ctx_.expressionFacts().name(original.getProto()));
        ctx_.state().prototypes.get(proto).setResolvedParamTypes(
            member->paramTypes);
        ctx_.state().prototypes.get(proto).setResolvedReturnType(
            member->returnType);
        std::vector<std::pair<std::string, TypePtr>> bindings;
        for (size_t i = 0; i < typeArgs.size(); ++i) {
          bindings.emplace_back(genericInfo->typeParameters[i].name,
                                typeArgs[i]);
        }
        ctx_.state().prototypes.get(proto).setTypeBindings(std::move(bindings));
        function->setPrecompiled(false);
        ctx_.state().functions.retain(
            ctx_.declarationRegistry().getDeclarationId(original),
            member->declarationId, function);
        if (declaration.hasDefaultImpl && !function->getProto().isGeneric()) {
          pendingBodies_.push_back({ctx_.scope(), receiver, function, true});
        }
      }
    }

    // Pop the scope
    ctx_.exitScope();
  }

  sema_.builder().constructInterfaceDefinition(specializedInterface,
                                               *genericInfo->AST);
  return specializedInterface;
}

// -------------------------------------------------------------------
// Generic enum instantiation (monomorphization, mirrors generic classes):
// resolve each variant's payload annotations under the type parameter
// bindings and register the specialized EnumType. Specializations are
// recorded on the template AST, like other generic ASTs.
// -------------------------------------------------------------------

std::shared_ptr<sun::types::EnumType>
GenericSpecializer::instantiateGenericEnum(
    const std::string& baseName, const std::vector<TypePtr>& typeArgs) {
  auto* info = ctx_.lookupGenericEnum(baseName);
  return info ? instantiateGenericEnum(*info, typeArgs) : nullptr;
}

std::shared_ptr<sun::types::EnumType>
GenericSpecializer::instantiateGenericEnum(
    const GenericEnumInfo& info, const std::vector<TypePtr>& typeArgs) {
  const auto* genericInfo = &info;
  if (!genericInfo->AST) {
    logAndThrowError("Generic enum has no declaration");
  }
  const auto baseName = genericInfo->qualifiedName.display();
  const auto& templateName = genericInfo->qualifiedName.baseName;

  if (typeArgs.size() != genericInfo->typeParameters.size()) {
    logAndThrowError("Generic enum '" + baseName + "' expects " +
                     std::to_string(genericInfo->typeParameters.size()) +
                     " type argument(s), got " +
                     std::to_string(typeArgs.size()));
  }
  {
    SemanticContext::ScopeSwitchGuard definitionScope(
        ctx_, SemanticContext::definitionScopeOf(*genericInfo));
    SemanticContext::SourceFileGuard definitionFile(
        ctx_, genericInfo->AST->getSourceFileId());
    checkTypeParameterConstraints(genericInfo->typeParameters, typeArgs,
                                  "generic enum", baseName);
  }

  // Resolve unresolved payloads for template signatures, but only record
  // concrete enum specializations for code generation.
  const bool abstractShape = anyMentionsTypeParameter(typeArgs);

  SpecializationKey key{
      ctx_.declarationRegistry().getDeclarationId(*(genericInfo->AST)),
      {},
      typeArgs,
      std::nullopt};
  if (auto existingId = ctx_.types()->findSpecialization(key)) {
    auto existing = ctx_.types()->getEnum(existingId);

    return existing;
  }
  auto instanceId = ctx_.types()->specialize(key);
  ctx_.state().resolvingSpecializations.insert(instanceId);
  auto finishSignature = llvm::make_scope_exit(
      [&] { ctx_.state().resolvingSpecializations.erase(instanceId); });
  auto specialized =
      ctx_.types()->getEnum(instanceId, genericInfo->qualifiedName);

  specialized->setUnderlyingType(
      Types::fromString(genericInfo->AST->getUnderlyingTypeName()));
  specialized->setGenericQualifiedName(genericInfo->qualifiedName);
  specialized->setBaseName(templateName);
  specialized->setGenericOrigin(templateName, typeArgs);
  specialized->setVisibility(genericInfo->AST->getVisibility());
  specialized->setQualifiedName(genericInfo->qualifiedName);

  {
    /**
     * Payload annotations resolve in the enum's definition scope; the result
     * is registered in the requesting scope below
     */
    SemanticContext::ScopeSwitchGuard definitionScope(
        ctx_, SemanticContext::definitionScopeOf(*genericInfo));
    SemanticContext::SourceFileGuard definitionFile(
        ctx_, genericInfo->AST->getSourceFileId());
    ctx_.enterTypeParamScope(typeParameterNames(genericInfo->typeParameters),
                             typeArgs);
    for (const auto& variant : genericInfo->AST->getVariants()) {
      auto variantId = ctx_.state().declarationRegistry.registerDeclaration(
          DeclarationKind::Variant, variant.name, instanceId,
          ctx_.state()
              .declarationRegistry.getDeclarationRecord(instanceId)
              .module,
          {},
          ctx_.declarationRegistry()
              .getDeclarationIdentity(variant.declaration)
              .id);
      specialized->addVariant(variant.name, variant.value, variantId);
      if (!variant.hasPayload()) {
        continue;
      }
      std::vector<TypePtr> payloadTypes;
      for (const auto& annot : variant.payloadTypes) {
        auto payloadType = sema_.typeResolver().typeAnnotationToType(annot);
        // A generic enum's sole first-variant payload becomes unit for void.
        if (payloadType->isVoid() && variant.payloadTypes.size() == 1 &&
            &variant == &genericInfo->AST->getVariants().front()) {
          continue;
        }
        if (!abstractShape) {
          type_analysis::validateEnumPayloadType(
              payloadType, *specialized, variant.name, variant.location);
        }
        payloadTypes.push_back(std::move(payloadType));
      }
      specialized->setVariantPayloadTypes(variant.name,
                                          std::move(payloadTypes));
    }
    ctx_.exitScope();
  }

  // Publish completed enum metadata; the type registry already owns the
  // instance.
  if (!abstractShape) {
    sema_.builder().constructEnumDefinition(specialized);
  }
  return specialized;
}

TypePtr GenericSpecializer::genericFunctionSignature(
    const GenericFunctionInfo& genericInfo,
    const std::vector<TypePtr>& typeArgs) {
  ctx_.enterTypeParamScope(typeParameterNames(genericInfo.typeParameters),
                           typeArgs);
  std::vector<TypePtr> paramTypes;
  for (const auto& [name, annot] : genericInfo.params) {
    paramTypes.push_back(sema_.typeResolver().typeAnnotationToType(annot));
  }
  TypePtr returnType =
      genericInfo.returnType
          ? sema_.typeResolver().typeAnnotationToType(*genericInfo.returnType)
          : Types::Void();
  ctx_.exitScope();
  bool canThrow = genericInfo.AST && genericInfo.AST->getProto().canThrow();
  return Types::Function(returnType, paramTypes, canThrow);
}

bool GenericSpecializer::templateStillAbstract(
    const GenericFunctionInfo& genericInfo,
    const std::vector<TypePtr>& typeArgs) {
  if (anyMentionsTypeParameter(typeArgs)) {
    return true;
  }
  // A template with no type parameters of its own still cannot be
  // specialized while a type parameter it borrows from an enclosing generic
  // is unbound — `function build(args...: _params_of<T>)` inside `outer<T>`.
  const PrototypeAST* proto =
      genericInfo.AST ? &genericInfo.AST->getProto() : nullptr;
  if (!proto || !proto->hasVariadicTypeAnnotation()) {
    return false;
  }
  // `_params_of` is not a type of its own; what may still be abstract is what
  // it is applied to.
  const sun::ast::TypeAnnotation& annot = proto->getVariadicTypeAnnotation();
  if (annot.typeArguments.empty()) {
    return false;
  }

  ctx_.enterTypeParamScope(typeParameterNames(genericInfo.typeParameters),
                           typeArgs);
  bool abstract = false;
  for (const auto& arg : annot.typeArguments) {
    abstract = abstract ||
               sun::semantic_analysis::type_analysis::mentionsTypeParameter(
                   sema_.typeResolver().typeAnnotationToType(*arg));
  }
  ctx_.exitScope();
  return abstract;
}

}  // namespace sun::semantic_analysis
