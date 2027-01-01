/** @file Creates and retains generic instances for one analysis session. */
#include "semantic_analysis/specialization/generic_specializer.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/prototype_ast.h"
#include "ast/type_annotation.h"
#include "ast/type_constraint.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/call_analysis/method_signature_set.h"
#include "semantic_analysis/class_analysis/field_initialization.h"
#include "semantic_analysis/class_analysis/packed_layout.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/analysis_session.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "semantic_analysis/type_analysis/type_rules.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "semantic_analysis/type_registry.h"
#include "support/config.h"
#include "support/error.h"
#include "support/timing/timing_stage.h"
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

GenericSpecializer::SignaturePreparationGuard::SignaturePreparationGuard(
    SpecializationEntry& entry)
    : entry_(entry),
      previous_(std::exchange(entry.preparation, PreparationState::Preparing)),
      exceptionCount_(std::uncaught_exceptions()) {}

GenericSpecializer::SignaturePreparationGuard::~SignaturePreparationGuard() {
  if (std::uncaught_exceptions() == exceptionCount_ &&
      previous_ != PreparationState::Preparing) {
    finish();
  } else {
    entry_.preparation = previous_;
  }
}

void GenericSpecializer::SignaturePreparationGuard::finish() {
  entry_.preparation = PreparationState::Ready;
}

AnalysisContext& GenericSpecializer::getContext(
    SemanticAnalyzer& analyzer) const {
  auto& context = analyzer.state();
  if (&context.declarationRegistry() != &declarations_) {
    logAndThrowError(
        "Specialization worker belongs to another analysis session");
  }
  return context;
}

DeclarationId GenericSpecializer::reserveSpecialization(
    const SpecializationKey& key) {
  std::lock_guard lock(mutex_);
  if (auto id = findSpecialization(key)) {
    return id;
  }
  const auto& source = declarations_.getDeclarationRecord(key.source);
  auto id = declarations_.registerDeclaration(
      declarations_.getSourceKind(key.source), source.name,
      key.enclosing ? key.enclosing : source.owner, source.module,
      key.getIdentity(declarations_), key.source);
  entries_[id].source = key.source;
  entries_[id].key = key;
  specializations_.emplace(key, id);
  return id;
}

DeclarationId GenericSpecializer::findSpecialization(
    const SpecializationKey& key) const {
  std::lock_guard lock(mutex_);
  const auto found = specializations_.find(key);
  if (found == specializations_.end()) {
    return {};
  }
  const auto& entry = entries_.at(found->second);
  if (entry.failure) {
    std::rethrow_exception(entry.failure);
  }
  return found->second;
}

std::optional<SpecializationKey> GenericSpecializer::getSpecialization(
    DeclarationId id) const {
  std::lock_guard lock(mutex_);
  const auto found = entries_.find(id);
  return found == entries_.end() ? std::nullopt : found->second.key;
}

bool GenericSpecializer::isPreparing(DeclarationId id) const {
  std::lock_guard lock(mutex_);
  const auto found = entries_.find(id);
  return found != entries_.end() &&
         found->second.preparation == PreparationState::Preparing;
}

void GenericSpecializer::retainSyntax(DeclarationId source,
                                      DeclarationId instance,
                                      std::shared_ptr<ast::ExprAST> syntax) {
  std::lock_guard lock(mutex_);
  auto& entry = entries_[instance];
  if (entry.syntax && entry.syntax != syntax) {
    logAndThrowError("Specialization syntax was already constructed");
  }
  if (entry.source && entry.source != source) {
    logAndThrowError("Specialization source declaration changed");
  }
  if (syntax && !entry.syntax) {
    instancesByTemplate_[source].push_back(instance);
  }
  entry.source = source;
  entry.syntax = std::move(syntax);
}

std::shared_ptr<ast::ClassDefinitionAST> GenericSpecializer::getClassSyntax(
    DeclarationId id) const {
  std::lock_guard lock(mutex_);
  const auto found = entries_.find(id);
  return found == entries_.end()
             ? nullptr
             : std::dynamic_pointer_cast<ast::ClassDefinitionAST>(
                   found->second.syntax);
}

std::shared_ptr<ast::FunctionAST> GenericSpecializer::getFunctionSyntax(
    DeclarationId id) const {
  std::lock_guard lock(mutex_);
  const auto found = entries_.find(id);
  return found == entries_.end() ? nullptr
                                 : std::dynamic_pointer_cast<ast::FunctionAST>(
                                       found->second.syntax);
}

template <typename Syntax>
std::map<DeclarationId, std::shared_ptr<Syntax>>
GenericSpecializer::getInstances(DeclarationId templateDeclaration) const {
  std::lock_guard lock(mutex_);
  std::map<DeclarationId, std::shared_ptr<Syntax>> result;
  const auto found = instancesByTemplate_.find(templateDeclaration);
  if (found == instancesByTemplate_.end()) {
    return result;
  }
  for (const auto id : found->second) {
    if (auto syntax =
            std::dynamic_pointer_cast<Syntax>(entries_.at(id).syntax)) {
      result.emplace(id, std::move(syntax));
    }
  }
  return result;
}

std::map<DeclarationId, std::shared_ptr<ast::ClassDefinitionAST>>
GenericSpecializer::getClassInstances(DeclarationId templateDeclaration) const {
  return getInstances<ast::ClassDefinitionAST>(templateDeclaration);
}

std::map<DeclarationId, std::shared_ptr<ast::FunctionAST>>
GenericSpecializer::getFunctionInstances(
    DeclarationId templateDeclaration) const {
  return getInstances<ast::FunctionAST>(templateDeclaration);
}

void GenericSpecializer::registerLifetimeParameters(DeclarationId instance,
                                                    DeclarationId origin) {
  const auto& record = declarations_.getDeclarationRecord(instance);
  auto parameters = record.getLifetimeParameters();
  for (const auto source :
       declarations_.getDeclarationRecord(origin).getLifetimeParameters()) {
    const auto& parameter = declarations_.getDeclarationRecord(source);
    parameters.push_back(declarations_.registerDeclaration(
        DeclarationKind::LifetimeParameter, parameter.name, instance,
        record.module, {}, source));
  }
  declarations_.setLifetimeParameters(instance, std::move(parameters));
}

void GenericSpecializer::queueSpecialization(
    SemanticAnalyzer& analyzer, DeclarationId declaration,
    std::shared_ptr<ClassType> ownerClass, bool isMethod) {
  auto& entry = entries_.at(declaration);
  if (!entry.bodyAnalysisScheduled) {
    const auto module = declarations_.getDeclarationRecord(declaration).module;
    entry.ownerClass = std::move(ownerClass);
    entry.isMethod = isMethod;
    entry.queueOrder = nextQueueOrder_++;
    pendingSpecializations_[module].push_back(declaration);
    entry.bodyAnalysisScheduled = true;
  }
  claimSpecializationBody(
      getContext(analyzer), declaration,
      analyzer.analysisResult().needsSemanticBody(declaration));
}

void GenericSpecializer::claimSpecializationBody(const AnalysisContext& context,
                                                 DeclarationId declaration,
                                                 bool needsBody) {
  const auto found = entries_.find(declaration);
  if (found == entries_.end()) {
    return;
  }
  auto& entry = found->second;
  if (entry.failure) {
    std::rethrow_exception(entry.failure);
  }
  if (entry.bodyAnalysisScheduled && !entry.bodyAnalysisContext &&
      !context.isCollectingDeclarations() && needsBody) {
    entry.bodyAnalysisContext = &context;
  }
}

std::vector<DeclarationId> GenericSpecializer::getQueuedSpecializationModules()
    const {
  std::lock_guard lock(mutex_);
  std::vector<DeclarationId> modules;
  modules.reserve(pendingSpecializations_.size());
  for (const auto& [module, specializations] : pendingSpecializations_) {
    modules.push_back(module);
  }
  return modules;
}

void GenericSpecializer::releaseBodyClaims(const AnalysisContext& context) {
  std::lock_guard lock(mutex_);
  for (auto& [id, entry] : entries_) {
    if (entry.bodyAnalysisContext == &context) {
      entry.bodyAnalysisContext = nullptr;
    }
  }
}

void GenericSpecializer::discardQueuedSpecializations() {
  std::lock_guard lock(mutex_);
  discardQueuedSpecializations(pendingSpecializations_);
}

void GenericSpecializer::discardQueuedSpecializations(
    SpecializationQueues& queues) {
  const auto failure = std::current_exception();
  for (const auto& [module, specializations] : queues) {
    for (const auto declaration : specializations) {
      auto& entry = entries_.at(declaration);
      if (failure) {
        entry.failure = failure;
      }
      entry.ownerClass.reset();
    }
  }
  queues.clear();
}

bool GenericSpecializer::hasQueuedSpecializations() const {
  std::lock_guard lock(mutex_);
  return !pendingSpecializations_.empty();
}

void GenericSpecializer::checkTypeParameterConstraints(
    SemanticAnalyzer& analyzer,
    const std::vector<sun::ast::TypeParameter>& typeParams,
    const std::vector<TypePtr>& typeArgs, const std::string& what,
    const std::string& name, std::optional<SourceLocation> loc) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  const auto constrainedArguments =
      constrainedTypeArguments(typeParams, typeArgs);
  if (constrainedArguments.empty()) {
    return;
  }
  AnalysisContext::ScopeSwitchGuard bindings(context, &context.currentScope());
  context.enterTypeParamScope(typeParameterNames(typeParams), typeArgs);
  for (const auto& [parameter, arg, constraint] : constrainedArguments) {
    TypePtr requirement =
        constraint.typeArguments.empty()
            ? analyzer.typeResolver().typeAnnotationToType(
                  constraint.toAnnotation())
            : analyzer.typeResolver().resolveConstraintInterface(constraint);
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
      analyzer.interfaces().ensureClassInterfaces(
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

DeclarationId GenericSpecializer::lookupGenericClassOf(
    SemanticAnalyzer& analyzer, const ClassType& specialized) const {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  return context.lookupGenericClass(
      specialized.sourceDeclaration(context.declarationRegistry()));
}

// Instantiate a generic class with specific type arguments
std::shared_ptr<ClassType> GenericSpecializer::instantiateGenericClass(
    SemanticAnalyzer& analyzer, const std::string& baseName,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  const auto templateDeclaration = context.lookupGenericClass(baseName);
  if (!templateDeclaration) {
    logAndThrowError("Unknown generic class '" + baseName + "'");
  }
  return instantiateGenericClass(analyzer, templateDeclaration, typeArgs);
}

std::shared_ptr<ClassType> GenericSpecializer::instantiateGenericClass(
    SemanticAnalyzer& analyzer, DeclarationId templateDeclaration,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  DeclarationId instanceId;
  try {
    auto& context = getContext(analyzer);
    const auto* templateSyntax =
        context.analysisSession()
            .getDeclarationSyntax<sun::ast::ClassDefinitionAST>(
                templateDeclaration);
    if (!templateSyntax) {
      logAndThrowError("Generic class has no declaration");
    }
    const auto& templateName =
        context.analysisSession().getDeclarationName(templateDeclaration);
    const auto parameterCount = context.declarationRegistry()
                                    .getDeclarationRecord(templateDeclaration)
                                    .getTypeParameters()
                                    .size();

    const std::string& baseName = templateName.baseName;

    SpecializationKey key{templateDeclaration, {}, typeArgs, std::nullopt};
    instanceId = reserveSpecialization(key);

    /**
     * The template's members, interfaces and bodies are analyzed in the scope
     * the template was declared in, wherever this instantiation was requested
     * from: names resolve as they do at the definition site (transitive
     * dependencies of its module included) and access control sees the
     * template's own module.
     */
    AnalysisContext::DeclarationScopeGuard definitionScope(context,
                                                         templateDeclaration);

    // Resolve members of shapes such as Vec<Sample<T>> for template signatures.
    // Only concrete specializations may have their bodies checked and emitted.
    const bool abstractShape = anyMentionsTypeParameter(typeArgs);

    if (entries_.at(instanceId).preparation != PreparationState::Reserved) {
      auto existing = context.types()->getClass(instanceId);
      if (auto syntax = getClassSyntax(instanceId); syntax && !abstractShape) {
        analyzer.declarations().prepareMethodDeclarations(existing);
        analyzer.declarations().prepareClassDeclaration(existing, syntax.get());
        analyzer.declarations().prepareClassContracts(
            existing->getDeclarationId());
        claimSpecializationBody(
            context, instanceId,
            analyzer.analysisResult().needsSemanticBody(instanceId));
      }
      return existing;
    }
    SignaturePreparationGuard preparation(entries_.at(instanceId));
    if (typeArgs.size() != parameterCount) {
      logAndThrowError("Generic class '" + baseName + "' expects " +
                       std::to_string(parameterCount) +
                       " type arguments, got " +
                       std::to_string(typeArgs.size()));
    }
    const bool compiledShape =
        !abstractShape && templateSyntax->isPrecompiled() &&
        templateSyntax->hasCompiledSpecialization(
            sun::semantic_analysis::PersistentDeclarationId::fromDeclaration(
                instanceId, context.declarationRegistry())
                .encoding());
    auto specializedClass = context.types()->getSpecializedClass(
        instanceId, templateName, templateName, typeArgs);
    checkTypeParameterConstraints(analyzer, templateSyntax->getTypeParameters(),
                                  typeArgs, "generic class", baseName);

    specializedClass->setLifetimeParams(sun::ast::lifetimeParameterNames(
        templateSyntax->getLifetimeParameters()));

    // Retain class identity above its explicit parameter environment.
    context.enterClassScope(templateName);
    auto& parameters = context.enterTypeParamScope(
        typeParameterNames(templateSyntax->getTypeParameters()), typeArgs);
    context.registerDeclarationDefinitionScope(instanceId, &parameters);

    registerLifetimeParameters(instanceId, templateDeclaration);
    context.bindDeclarationParameterScope(instanceId, parameters);
    context.prepareDeclarationParameterScope(instanceId);

    // Layout is a property of the generic definition, so every specialization
    // inherits its packing and explicit alignment requirements.
    specializedClass->setPacked(templateSyntax->isPacked());
    specializedClass->setAlignment(templateSyntax->getAlignment());
    specializedClass->setVisibility(templateSyntax->getVisibility());

    // Add fields with substituted types (skip if type already exists or already
    // has fields from a previous instantiation in another scope)
    if (specializedClass->getFields().empty()) {
      for (const auto& field : templateSyntax->getFields()) {
        auto fieldType =
            analyzer.typeResolver().typeAnnotationToType(field.type);
        // Checked per specialization: whether a type argument is packable is
        // only knowable once T is substituted
        checkPackedFieldType(*templateSyntax, field, fieldType);
        auto id = context.declarationRegistry().registerDeclaration(
            DeclarationKind::Field, field.name, instanceId,
            context.analysisSession()
                .declarationRegistry.getDeclarationRecord(instanceId)
                .module,
            {},
            context.declarationRegistry().getDeclarationId(field.declaration));
        context.registerDeclarationDefinitionScope(id, &context.currentScope());
        specializedClass->addField(field.name, fieldType, id).visibility =
            field.visibility;
      }
    }

    // Handle implemented interfaces from the generic class definition
    // Substitute type parameters and add to the specialized class
    std::vector<sun::ast::ImplementedInterfaceAST> interfacesClone;
    for (const auto& ifaceRef : templateSyntax->getImplementedInterfaces()) {
      auto interfaceType = analyzer.interfaces().resolveImplementedInterface(
          *templateSyntax, ifaceRef);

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
    auto savedClass = context.getCurrentClass();
    context.setCurrentClass(specializedClass);

    // Clone fields for specialized AST (TypeAnnotation as-is - codegen uses
    // ClassType for resolved types)
    std::vector<sun::ast::ClassFieldDecl> fieldsClone;
    for (const auto& field : templateSyntax->getFields()) {
      fieldsClone.push_back(
          {field.name, field.type, field.location, field.visibility, field.doc,
           field.initializer && !compiledShape ? field.initializer->clone()
                                               : nullptr});
    }

    for (size_t i = 0; i < fieldsClone.size(); ++i) {
      auto& field = fieldsClone[i];
      context.declarationRegistry().setDeclarationId(
          field.declaration,
          specializedClass->getField(field.name)->declarationId);
    }

    // Clone methods for specialized AST - each specialization gets its own
    // method ASTs so resolved types don't conflict between specializations
    std::vector<sun::ast::ClassMethodDecl> methodsClone;
    for (const auto& methodDecl : templateSyntax->getMethods()) {
      sun::ast::ClassMethodDecl methodClone;
      if (compiledShape && !context.analysisSession().isTemplate(
                               methodDecl.function->getProto())) {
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
    auto methodScope = templateName.scopePath;
    methodScope.push_back(templateName.baseName);
    for (size_t i = 0; i < methodsClone.size(); ++i) {
      analyzer.prepareGenerated(*methodsClone[i].function, methodScope,
                                instanceId,
                                templateSyntax->getMethods()[i].function.get());
    }

    // PASS 1: Register all methods first (so methods can call each other)
    MethodSignatureSet methodSignatures(context, analyzer.typeResolver());
    for (size_t i = 0; i < methodsClone.size(); ++i) {
      const auto& methodClone = methodsClone[i];
      const auto& proto = methodClone.function->getProto();

      // Resolve class bindings while retaining declared method parameters.
      auto signature =
          analyzer.declarations().resolveCallableInputs(*methodClone.function);
      TypePtr returnType = signature.returnType;
      std::vector<TypePtr> paramTypes = std::move(signature.paramTypes);
      if (!methodSignatures.insert(proto, paramTypes)) {
        logAndThrowError("Function '" + proto.getName() +
                             "' is already defined in this scope",
                         methodClone.function->getLocation());
      }

      // Attach the resolved method to this concrete class.
      auto& method = specializedClass->addMethod(
          proto.getName(), returnType, paramTypes, methodClone.isConstructor,
          proto.getTypeParameterNames(), proto.canThrow());
      method.declarationId =
          context.declarationRegistry().getDeclarationId(proto);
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
      context.declarationNames().setName(clonedProto, signature.qualifiedName);
      context.setCallableParamTypes(
          context.analysisSession().declarationRegistry.getDeclarationId(
              clonedProto),
          paramTypes);
      context.setCallableReturnType(
          context.analysisSession().declarationRegistry.getDeclarationId(
              clonedProto),
          returnType);

      // Register the method by its source name (skip if type already
      // exists)
      std::string methodNameForScope = proto.getName();

      // For methods, add 'this' as first parameter type
      std::vector<TypePtr> methodParamTypes;
      methodParamTypes.push_back(specializedClass);  // this parameter
      for (const auto& pt : paramTypes) {
        methodParamTypes.push_back(pt);
      }
      CallableInputs methodInfo{returnType, methodParamTypes, {}};
      methodInfo.declarationId =
          context.declarationRegistry().getDeclarationId(proto);
      context.currentScope().declareFunction(context, methodNameForScope,
                                             methodInfo.declarationId,
                                             context.currentLocation());
    }

    // Compiled shapes need local signatures, but their bodies and constructor
    // checks were completed when the bundle was built.
    bool needsPass2 = parameterCount != 0;
    if (compiledShape || (templateSyntax->isPrecompiled() && !needsPass2)) {
      // Create specialized AST even for precompiled classes
      auto specializedAST = std::make_shared<ClassDefinitionAST>(
          baseName, std::vector<sun::ast::TypeParameter>{},
          std::move(interfacesClone), std::move(fieldsClone),
          std::move(methodsClone), templateSyntax->isPrecompiled());
      context.declarationRegistry().setDeclarationId(*specializedAST,
                                                     instanceId);
      specializedAST->setLifetimeParameters(
          templateSyntax->getLifetimeParameters());
      specializedAST->setIsPacked(templateSyntax->isPacked());
      specializedAST->setAlignment(templateSyntax->getAlignment());
      specializedAST->setVisibility(templateSyntax->getVisibility());

      // Keep instantiated syntax in this analysis session until its body is
      // resolved.
      retainSyntax(templateDeclaration, instanceId, specializedAST);
      context.bindDeclarationSyntax(instanceId, specializedAST.get());

      // Imported instances still need local requirement-to-method identities.
      analyzer.interfaces().validateInterfaceImplementation(*specializedAST,
                                                            specializedClass);
      preparation.finish();
      analyzer.declarations().prepareMethodDeclarations(specializedClass);
      analyzer.declarations().prepareClassDeclaration(specializedClass,
                                                      specializedAST.get());
      analyzer.declarations().prepareClassContracts(
          specializedClass->getDeclarationId());

      // Restore old class context
      context.setCurrentClass(savedClass);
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
    context.declarationRegistry().setDeclarationId(*specializedAST, instanceId);
    // Lifetime declarations are erased from specialization keys but stay on
    // specialized syntax so construction can publish each class's contracts.
    specializedAST->setLifetimeParameters(
        templateSyntax->getLifetimeParameters());
    specializedAST->setIsPacked(templateSyntax->isPacked());
    specializedAST->setAlignment(templateSyntax->getAlignment());
    specializedAST->setVisibility(templateSyntax->getVisibility());
    specializedAST->setLocation(templateSyntax->getLocation());
    specializedAST->inheritSourceFile(templateSyntax->getSourceFileId());

    // Interface conformance is checked per specialization (signatures are
    // only known once T is substituted)
    analyzer.interfaces().validateInterfaceImplementation(*specializedAST,
                                                          specializedClass);
    preparation.finish();

    // Keep instantiated syntax in this analysis session until its body is
    // resolved.
    retainSyntax(templateDeclaration, instanceId, specializedAST);
    context.bindDeclarationSyntax(instanceId, specializedAST.get());

    // An abstract shape's bodies are never checked here. Only its members are
    // wanted, and those are in place by now; the bodies are checked when a real
    // specialization is made, which is also the only version anyone emits.
    // Checking them here would mean checking them against a type argument that
    // is not a type — `Thread<_return_type_of<F>>` names what F returns, which
    // nothing can answer until F is known.
    if (abstractShape) {
      context.setCurrentClass(savedClass);
      return specializedClass;
    }

    analyzer.declarations().prepareMethodDeclarations(specializedClass);
    analyzer.declarations().prepareClassDeclaration(specializedClass,
                                                    specializedAST.get());
    analyzer.declarations().prepareClassContracts(
        specializedClass->getDeclarationId());
    for (const auto& method : specializedAST->getMethods()) {
      analyzer.declarations().prepareFunctionDeclaration(
          context.declarationRegistry().getDeclarationId(*method.function));
    }
    queueSpecialization(
        analyzer,
        context.declarationRegistry().getDeclarationId(*specializedAST),
        specializedClass);

    // Restore old class context
    context.setCurrentClass(savedClass);

    return specializedClass;
  } catch (...) {
    if (instanceId) {
      entries_.at(instanceId).failure = std::current_exception();
    }
    throw;
  }
}

DeclarationId GenericSpecializer::takeQueuedSpecialization(
    SemanticAnalyzer& analyzer, SpecializationQueues& queues,
    BodySelection selection) {
  const auto end = queues.end();
  auto selectedModule = end;
  std::deque<DeclarationId>::iterator selectedSpecialization;
  for (auto owner = queues.begin(); owner != end; ++owner) {
    auto& specializations = owner->second;
    const auto candidate = std::find_if(
        specializations.begin(), specializations.end(),
        [&](DeclarationId declaration) {
          const auto* requester = entries_.at(declaration).bodyAnalysisContext;
          return (requester == &analyzer.state() ||
                  (selection == BodySelection::IncludeUnclaimed &&
                   !requester)) &&
                 analyzer.analysisResult().needsSemanticBody(declaration);
        });
    if (candidate == specializations.end()) {
      continue;
    }
    if (selectedModule == end ||
        entries_.at(*candidate).queueOrder <
            entries_.at(*selectedSpecialization).queueOrder) {
      selectedModule = owner;
      selectedSpecialization = candidate;
    }
  }
  if (selectedModule == end) {
    return {};
  }
  const auto declaration = *selectedSpecialization;
  entries_.at(declaration).bodyAnalysisContext = &analyzer.state();
  selectedModule->second.erase(selectedSpecialization);
  if (selectedModule->second.empty()) {
    queues.erase(selectedModule);
  }
  return declaration;
}

void GenericSpecializer::analyzeRequestedSpecializations(
    SemanticAnalyzer& analyzer) {
  std::lock_guard lock(mutex_);
  while (analyzeSpecializationBatch(analyzer, std::nullopt,
                                    BodySelection::RequestedOnly) != 0) {
  }
}

void GenericSpecializer::analyzeQueuedSpecializations(
    SemanticAnalyzer& analyzer, std::optional<DeclarationId> module) {
  std::lock_guard lock(mutex_);
  while (analyzeSpecializationBatch(analyzer, module,
                                    BodySelection::IncludeUnclaimed) != 0) {
  }
}

size_t GenericSpecializer::analyzeQueuedSpecializationBatch(
    SemanticAnalyzer& analyzer, std::optional<DeclarationId> module) {
  std::lock_guard lock(mutex_);
  return analyzeSpecializationBatch(analyzer, module,
                                    BodySelection::IncludeUnclaimed);
}

size_t GenericSpecializer::analyzeSpecializationBatch(
    SemanticAnalyzer& analyzer, std::optional<DeclarationId> module,
    BodySelection selection) {
  getContext(analyzer);
  support::TimingStage timing(
      support::timing_stages::SemanticAnalyzeSpecializationBodies);
  SpecializationQueues currentBatch;
  try {
    if (module) {
      auto owner = pendingSpecializations_.extract(*module);
      if (!owner.empty()) {
        currentBatch.insert(std::move(owner));
      }
    } else {
      currentBatch.swap(pendingSpecializations_);
    }
    size_t processedSpecializations = 0;
    while (const auto declaration =
               takeQueuedSpecialization(analyzer, currentBatch, selection)) {
      analyzeSpecializationBody(analyzer, declaration);
      ++processedSpecializations;
    }
    // Keep other requesters' bodies and unused imported bodies ahead of new
    // work. Later requests may make the unclaimed imported bodies necessary.
    for (const auto& [owner, remaining] : currentBatch) {
      auto& pending = pendingSpecializations_[owner];
      pending.insert(pending.begin(), remaining.begin(), remaining.end());
    }
    return processedSpecializations;
  } catch (...) {
    discardQueuedSpecializations(currentBatch);
    discardQueuedSpecializations(pendingSpecializations_);
    throw;
  }
}

void GenericSpecializer::analyzeSpecializationBody(SemanticAnalyzer& analyzer,
                                                   DeclarationId declaration) {
  auto& context = getContext(analyzer);
  auto& entry = entries_.at(declaration);
  try {
    const auto ownerClass = std::move(entry.ownerClass);
    AnalysisContext::DeclarationScopeGuard scope(context, declaration);
    const auto savedClass = context.getCurrentClass();
    /** Restore the caller's class on both success and failure. */
    auto restoreClass =
        llvm::make_scope_exit([&] { context.setCurrentClass(savedClass); });

    context.setCurrentClass(ownerClass);
    auto* syntax = const_cast<ast::ExprAST*>(
        context.analysisSession().getDeclarationSyntax(declaration));
    if (auto* definition = dynamic_cast<ClassDefinitionAST*>(syntax)) {
      analyzeClassBody(analyzer, *definition, ownerClass);
    } else if (auto* function = dynamic_cast<FunctionAST*>(syntax)) {
      const auto owner = declarations_.getDeclarationRecord(declaration).owner;
      if (owner &&
          declarations_.getSourceKind(owner) == DeclarationKind::Interface) {
        analyzer.analyzeTemplateBody(*function);
      } else {
        analyzeCallableBody(analyzer, *function, ownerClass, entry.isMethod);
      }
    } else {
      logAndThrowError("Deferred body has no registered source declaration");
    }
  } catch (...) {
    entry.failure = std::current_exception();
    throw;
  }
}

void GenericSpecializer::analyzeClassBody(
    SemanticAnalyzer& analyzer, ClassDefinitionAST& ast,
    std::shared_ptr<ClassType> classType) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  AnalysisContext::ScopeSwitchGuard parameters(
      context, context.analysisSession().getDeclarationParameterScope(
                   context.declarationRegistry().getDeclarationId(ast)));
  for (auto& method : ast.getMutableMethods()) {
    if (method.function->getProto().isGeneric()) {
      continue;
    }
    AnalysisContext::DeclarationScopeGuard definitionScope(
        context,
        context.declarationRegistry().getDeclarationId(*method.function));
    analyzer.bodies().analyzeMethodBody(*method.function, classType);
  }
  for (const auto& method : ast.getMethods()) {
    if (!method.isConstructor || method.function->getProto().isGeneric()) {
      continue;
    }
    checkFieldInitialization(
        context.expressionFacts(), context.analysisSession(), *method.function,
        *classType, ast.getMethods(),
        [&](const sun::ast::MemberAssignmentAST& assignment, bool startsLife) {
          analyzer.analysisResult().recordFieldInitialization(assignment,
                                                              startsLife);
        });
  }
  analyzer.declarations().prepareMethodDeclarations(classType);
  analyzer.declarations().prepareClassDeclaration(classType, &ast);
  analyzer.declarations().prepareClassContracts(classType->getDeclarationId());
}

void GenericSpecializer::analyzeCallableBody(
    SemanticAnalyzer& analyzer, FunctionAST& ast,
    std::shared_ptr<ClassType> classType, bool isMethod) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  analyzer.requireBodyAnalysisAllowed(ast);
  const auto& proto = ast.getProto();
  const auto declaration = context.declarationRegistry().getDeclarationId(ast);
  AnalysisContext::ScopeSwitchGuard parameters(
      context,
      context.analysisSession().getDeclarationParameterScope(declaration));
  const auto& paramTypes =
      context.analysisSession().getCallableParamTypes(declaration);
  auto returnType =
      context.analysisSession().getCallableReturnType(declaration);
  analyzer.declarations().prepareFunctionDeclaration(declaration);
  if (proto.isConstMethod()) {
    returnType = analyzer.typeResolver().createConstView(returnType);
  }
  context.enterFunctionScope(
      formatFunctionSignature(context.declarationNames().name(proto).display(),
                              paramTypes),
      context.declarationNames().name(proto), proto.canThrow(), returnType,
      /*isGenericSpecialization=*/true);
  prepareVariadicPack(analyzer, proto);
  if (isMethod) {
    context.declareVariable("this", classType, true, proto.isConstMethod(),
                            analyzer.declarations().getReceiver(ast));
  }
  for (size_t i = 0; i < proto.getArgs().size(); ++i) {
    context.declareVariable(
        proto.getArgs()[i].first, paramTypes[i], true, false,
        context.declarationRegistry().getSourceParameters(proto).at(i));
  }
  for (const auto& capture :
       context.analysisSession().getCallableCaptures(declaration)) {
    context.declareVariable(capture.name, capture.type, false, capture.isConst,
                            capture.declarationId);
  }
  analyzer.analysisResult().beginFunction(ast);
  analyzer.bodies().analyzeBlock(
      const_cast<sun::ast::BlockExprAST&>(ast.getBody()));
  analyzer.analysisResult().finishFunction(ast);
  context.exitScope();
}

// -------------------------------------------------------------------
// Value packs
// -------------------------------------------------------------------

void GenericSpecializer::prepareVariadicPack(SemanticAnalyzer& analyzer,
                                             const PrototypeAST& proto) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  if (!proto.hasVariadicParam()) {
    return;
  }
  auto* fnScope = context.currentFunctionScope();
  if (!fnScope) {
    return;
  }

  const sun::ast::VariadicParam& pack = proto.getVariadicParam();
  const auto& types = context.analysisSession().getCallableVariadicTypes(
      context.analysisSession().declarationRegistry.getDeclarationId(proto));

  // Keep the pack available even when it has no elements. Source lookup never
  // exposes the generated parameter labels.
  fnScope->variadicPack = {
      pack.name, types, context.declarationRegistry().getVariadicParameters(proto)};
  for (const auto parameter : fnScope->variadicPack->parameters) {
    if (!context.analysisSession()
             .getDeclarationConstruction(parameter)
             .definitionScope) {
      context.registerDeclarationDefinitionScope(parameter, fnScope);
    }
  }
}

void GenericSpecializer::applyVariadicParamTypes(
    SemanticAnalyzer& analyzer, PrototypeAST& clonedProto,
    const PrototypeAST& proto, const std::vector<TypePtr>& variadicArgTypes,
    std::optional<SourceLocation> loc) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  // The pack's arity and element types come from the call, which is what lets
  // one `create<Point>` site select init(i32) and another init(i32, i32).
  context.setCallableVariadicTypes(
      context.analysisSession().declarationRegistry.getDeclarationId(
          clonedProto),
      variadicArgTypes);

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
      analyzer.typeResolver().typeAnnotationToType(*annot.typeArguments[0]);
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
      context.setCallableVariadicTypes(
          context.analysisSession().declarationRegistry.getDeclarationId(
              clonedProto),
          constructor->paramTypes);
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
    context.setCallableVariadicTypes(
        context.analysisSession().declarationRegistry.getDeclarationId(
            clonedProto),
        *params);
  }
}

// -------------------------------------------------------------------
// Generic function support
// -------------------------------------------------------------------

// Type-argument inference for calls lives in generic_type_arguments.cpp.

DeclarationId GenericSpecializer::requireGenericSpecialization(
    SemanticAnalyzer& analyzer, DeclarationId genericInfo,
    const std::vector<TypePtr>& typeArgs, const std::string& displayName,
    std::optional<SourceLocation> loc,
    const std::optional<std::vector<TypePtr>>& variadicArgTypes) {
  auto specialized = instantiateGenericFunction(analyzer, genericInfo, typeArgs,
                                                variadicArgTypes);
  if (!specialized) {
    logAndThrowError("Failed to instantiate generic function '" + displayName +
                         "' with the given type arguments",
                     loc);
  }
  return *specialized;
}

std::optional<DeclarationId> GenericSpecializer::instantiateGenericFunction(
    SemanticAnalyzer& analyzer, DeclarationId genericInfo,
    const std::vector<TypePtr>& typeArgs,
    const std::optional<std::vector<TypePtr>>& variadicArgTypes) {
  std::lock_guard lock(mutex_);
  DeclarationId instanceId;
  try {
    auto& context = getContext(analyzer);
    const FunctionAST* genericFunc =
        context.analysisSession().getDeclarationSyntax<FunctionAST>(
            genericInfo);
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
    const std::string funcName =
        context.analysisSession().getDeclarationName(genericInfo).empty()
            ? proto.getName()
            : context.analysisSession()
                  .getDeclarationName(genericInfo)
                  .display();
    const auto& specializedName =
        context.analysisSession().getDeclarationName(genericInfo);

    SpecializationKey key{context.declarationRegistry().getDeclarationId(proto),
                          {},
                          typeArgs,
                          variadicArgTypes};
    instanceId = reserveSpecialization(key);
    SignaturePreparationGuard preparation(entries_.at(instanceId));
    if (auto existing = getFunctionSyntax(instanceId)) {
      analyzer.declarations().prepareFunctionDeclaration(
          context.declarationRegistry().getDeclarationId(*existing));
      claimSpecializationBody(
          context, instanceId,
          analyzer.analysisResult().needsSemanticBody(instanceId));
      return instanceId;
    }

    // Verify type argument count
    if (typeArgs.size() != typeParams.size()) {
      logAndThrowError("Generic function '" + funcName + "' expects " +
                       std::to_string(typeParams.size()) +
                       " type arguments, got " +
                       std::to_string(typeArgs.size()));
    }

    // Enter scope and bind type parameters
    // Analyze the body in the scope the template was declared in (a module,
    // or the enclosing specialized function for nested generics — that is
    // where its captures and outer type bindings live)
    AnalysisContext::DeclarationScopeGuard definitionScope(context, genericInfo);
    checkTypeParameterConstraints(analyzer, proto.getTypeParameters(), typeArgs,
                                  "generic function", funcName,
                                  proto.getLocation());
    context.enterTypeParamScope(typeParams, typeArgs);

    // Substitute parameter types
    std::vector<TypePtr> paramTypes;
    for (const auto& [argName, argType] : proto.getArgs()) {
      TypePtr paramType = analyzer.typeResolver().typeAnnotationToType(argType);

      // Generic functions follow the same ownership rules as ordinary
      // functions.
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
          analyzer.typeResolver().typeAnnotationToType(*proto.getReturnType());
    } else {
      returnType = Types::Void();
    }

    // Substitute capture types (field-by-field rebuild; keep byRef intact)
    std::vector<sun::semantic_analysis::Capture> substitutedCaptures;
    for (const auto& cap : context.analysisSession().getCallableCaptures(
             context.analysisSession().declarationRegistry.getDeclarationId(
                 proto))) {
      sun::semantic_analysis::Capture subCap = cap;
      subCap.type = analyzer.typeResolver().substituteTypeParameters(cap.type);
      substitutedCaptures.push_back(subCap);
    }

    // Clone the function AST and re-analyze with type parameter bindings.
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
    context.declarationNames().setName(clonedProto, specializedName);

    clonedProto.clearTypeParameters();
    context.declarationRegistry().setDeclarationId(*clonedFunc, instanceId);
    context.setCallableParamTypes(
        context.analysisSession().declarationRegistry.getDeclarationId(
            clonedProto),
        paramTypes);
    context.setCallableReturnType(
        context.analysisSession().declarationRegistry.getDeclarationId(
            clonedProto),
        returnType);
    context.setCallableCaptures(
        context.analysisSession().declarationRegistry.getDeclarationId(
            clonedProto),
        substitutedCaptures);

    if (variadicArgTypes) {
      applyVariadicParamTypes(analyzer, clonedProto, proto, *variadicArgTypes,
                              genericFunc->getLocation());
    }

    // Clear resolved types for fresh analysis
    context.expressionFacts().clearTree(*clonedFunc);
    context.declarationRegistry().setDeclarationId(*(clonedFunc), instanceId);
    analyzer.prepareGenerated(*clonedFunc, {}, genericFunc);
    context.prepareDeclarationParameterScope(instanceId);

    // Publish the prepared callable before recursion can request it again.
    clonedFunc->setPrecompiled(false);
    retainSyntax(context.declarationRegistry().getDeclarationId(*(genericFunc)),
                 instanceId, clonedFunc);
    analyzer.declarations().prepareFunctionDeclaration(
        context.declarationRegistry().getDeclarationId(*clonedFunc));

    // A nested function may borrow its definition's receiver, but a free
    // function must never inherit the class of the caller requesting it.
    std::shared_ptr<ClassType> enclosingClass;
    if (const auto* receiver = context.lookupVariable("this")) {
      auto receiverType = unwrapRef(receiver->type);
      if (receiverType && receiverType->isClass()) {
        enclosingClass = std::static_pointer_cast<ClassType>(receiverType);
      }
    }
    if (clonedFunc->hasBody()) {
      queueSpecialization(analyzer, instanceId, enclosingClass);
    }

    context.exitScope();  // type parameter scope

    return instanceId;
  } catch (...) {
    if (instanceId) {
      entries_.at(instanceId).failure = std::current_exception();
    }
    throw;
  }
}

// -------------------------------------------------------------------
// Generic method instantiation
// -------------------------------------------------------------------

// Find the generic method's FunctionAST on a class by name. Resolves the class
// definition (specialized AST when available, else the generic definition) and
// returns the first generic method matching `methodName`, or nullptr.
FunctionAST* GenericSpecializer::findGenericMethodAST(
    SemanticAnalyzer& analyzer, const ClassType* classType,
    const std::string& methodName) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  if (!classType) {
    return nullptr;
  }

  const auto templateDeclaration = lookupGenericClassOf(analyzer, *classType);
  const auto* classDef =
      context.analysisSession().getDeclarationSyntax<ClassDefinitionAST>(
          templateDeclaration);
  // Prefer generated member syntax when a concrete specialization exists.
  if (classDef && classType->isSpecialized()) {
    if (const auto specialized =
            getClassSyntax(classType->getDeclarationId())) {
      classDef = specialized.get();
    }
  }

  if (!classDef) {
    classDef =
        context.analysisSession().getDeclarationSyntax<ClassDefinitionAST>(
            classType->getDeclarationId());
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

DeclarationId GenericSpecializer::instantiateGenericMethod(
    SemanticAnalyzer& analyzer, std::shared_ptr<ClassType> classType,
    const std::string& methodName, const std::vector<TypePtr>& methodTypeArgs,
    const std::optional<std::vector<TypePtr>>& variadicArgTypes) {
  std::lock_guard lock(mutex_);
  DeclarationId instanceId;
  try {
    auto& context = getContext(analyzer);
    if (!classType || methodName.empty() || methodTypeArgs.empty()) {
      return {};
    }

    // Inside a generic template body (analyzed with T bound to itself), the
    // type args are still type parameters; a real specialization is created
    // when the enclosing generic is instantiated with concrete types.
    if (anyMentionsTypeParameter(methodTypeArgs) ||
        (variadicArgTypes && anyMentionsTypeParameter(*variadicArgTypes))) {
      return {};
    }

    // Preserve the source name; the specialization key identifies arguments.
    const auto specializedName =
        classType->getQualifiedName().memberNamed(methodName);

    // Find the method's FunctionAST from the class definition
    FunctionAST* genericMethodAST =
        findGenericMethodAST(analyzer, classType.get(), methodName);
    if (!genericMethodAST) {
      return {};  // Generic method not found
    }

    const PrototypeAST& proto = genericMethodAST->getProto();
    const auto& methodTypeParams = proto.getTypeParameters();

    // A variadic method's arity/types come from the actual call arguments. If
    // we weren't given them (nullopt, e.g. invoked from type inference), defer:
    // the call-site trigger will specialize with the real variadic arg types.
    if (proto.hasVariadicParam() && !variadicArgTypes) {
      return {};
    }

    SpecializationKey key{context.declarationRegistry().getDeclarationId(proto),
                          classType->getDeclarationId(), methodTypeArgs,
                          variadicArgTypes};
    instanceId = reserveSpecialization(key);
    SignaturePreparationGuard preparation(entries_.at(instanceId));
    if (getFunctionSyntax(instanceId)) {
      claimSpecializationBody(
          context, instanceId,
          analyzer.analysisResult().needsSemanticBody(instanceId));
      return instanceId;
    }
    if (methodTypeArgs.size() != methodTypeParams.size()) {
      logAndThrowError(
          "Type argument count mismatch for generic method " + methodName,
          genericMethodAST->getLocation());
    }
    AnalysisContext::DeclarationScopeGuard definitionScope(context, key.source);
    context.enterTypeParamScope(proto.getTypeParameterNames(), methodTypeArgs);
    checkTypeParameterConstraints(analyzer, methodTypeParams, methodTypeArgs,
                                  "generic method", methodName,
                                  genericMethodAST->getLocation());

    // Substitute types in parameters
    std::vector<TypePtr> paramTypes;
    for (const auto& [argName, argType] : proto.getArgs()) {
      paramTypes.push_back(
          analyzer.typeResolver().typeAnnotationToType(argType));
    }

    // Substitute return type
    TypePtr returnType = proto.hasReturnType()
                             ? analyzer.typeResolver().typeAnnotationToType(
                                   *proto.getReturnType())
                             : Types::Void();

    // Clone the function AST for specialization
    // clone() returns unique_ptr<ExprAST>, so cast to FunctionAST
    auto cloned = genericMethodAST->clone();
    auto clonedFunc = std::shared_ptr<FunctionAST>(
        static_cast<FunctionAST*>(cloned.release()));

    PrototypeAST& clonedProto =
        const_cast<PrototypeAST&>(clonedFunc->getProto());

    // Name the specialization here, where it is made; call sites copy this name
    // rather than spelling one of their own.
    context.declarationNames().setName(clonedProto, specializedName);

    // Clear type parameters (this is no longer a generic method)
    clonedProto.clearTypeParameters();

    // Store resolved types on prototype for codegen
    context.declarationRegistry().setDeclarationId(*clonedFunc, instanceId);
    context.setCallableParamTypes(
        context.analysisSession().declarationRegistry.getDeclarationId(
            clonedProto),
        paramTypes);
    context.setCallableReturnType(
        context.analysisSession().declarationRegistry.getDeclarationId(
            clonedProto),
        returnType);

    if (proto.hasVariadicParam() && variadicArgTypes) {
      applyVariadicParamTypes(analyzer, clonedProto, proto, *variadicArgTypes,
                              genericMethodAST->getLocation());
    }

    // Clear any stale resolved types from previous specializations
    context.expressionFacts().clearTree(*clonedFunc);
    context.declarationRegistry().setDeclarationId(*(clonedFunc), instanceId);
    analyzer.prepareGenerated(*clonedFunc, {}, genericMethodAST);
    context.prepareDeclarationParameterScope(instanceId);

    // Recursive calls must see this same prototype and its prepared binders.
    clonedFunc->setPrecompiled(false);
    retainSyntax(
        context.declarationRegistry().getDeclarationId(*(genericMethodAST)),
        instanceId, clonedFunc);
    analyzer.declarations().prepareFunctionDeclaration(
        context.declarationRegistry().getDeclarationId(*clonedFunc));

    if (clonedFunc->hasBody()) {
      queueSpecialization(analyzer, instanceId, classType, true);
    }
    context.exitScope();  // type parameter scope

    return instanceId;
  } catch (...) {
    if (instanceId) {
      entries_.at(instanceId).failure = std::current_exception();
    }
    throw;
  }
}

// -------------------------------------------------------------------
// Interface support
// -------------------------------------------------------------------

// -------------------------------------------------------------------
// Generic interface support
// -------------------------------------------------------------------

std::shared_ptr<InterfaceType> GenericSpecializer::instantiateGenericInterface(
    SemanticAnalyzer& analyzer, const std::string& baseName,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  const auto templateDeclaration = context.lookupGenericInterface(baseName);
  if (!templateDeclaration) {
    logAndThrowError("Unknown generic interface '" + baseName + "'");
  }
  return instantiateGenericInterface(analyzer, templateDeclaration, typeArgs);
}

std::shared_ptr<InterfaceType> GenericSpecializer::instantiateGenericInterface(
    SemanticAnalyzer& analyzer, DeclarationId templateDeclaration,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  DeclarationId instanceId;
  try {
    auto& context = getContext(analyzer);
    const auto* templateSyntax =
        context.analysisSession()
            .getDeclarationSyntax<sun::ast::InterfaceDefinitionAST>(
                templateDeclaration);
    if (!templateSyntax) {
      logAndThrowError("Generic interface has no declaration");
    }
    const auto& templateName =
        context.analysisSession().getDeclarationName(templateDeclaration);
    const auto parameterCount = context.declarationRegistry()
                                    .getDeclarationRecord(templateDeclaration)
                                    .getTypeParameters()
                                    .size();

    const auto baseName = templateName.display();

    SpecializationKey key{templateDeclaration, {}, typeArgs, std::nullopt};
    instanceId = reserveSpecialization(key);

    if (entries_.at(instanceId).preparation != PreparationState::Reserved) {
      auto existing = context.types()->getInterface(instanceId);

      analyzer.declarations().prepareMethodDeclarations(existing);
      analyzer.declarations().prepareInterfaceDeclaration(existing,
                                                          *templateSyntax);
      for (const auto& method : existing->getMethods()) {
        claimSpecializationBody(
            context, method.declarationId,
            analyzer.analysisResult().needsSemanticBody(method.declarationId));
      }
      return existing;
    }
    SignaturePreparationGuard preparation(entries_.at(instanceId));
    if (typeArgs.size() != parameterCount) {
      logAndThrowError("Generic interface '" + baseName + "' expects " +
                       std::to_string(parameterCount) +
                       " type arguments, got " +
                       std::to_string(typeArgs.size()));
    }
    auto specializedInterface = context.types()->getSpecializedInterface(
        instanceId, templateName, templateName, typeArgs);
    {
      AnalysisContext::DeclarationScopeGuard definitionScope(context,
                                                           templateDeclaration);
      checkTypeParameterConstraints(analyzer,
                                    templateSyntax->getTypeParameters(),
                                    typeArgs, "generic interface", baseName);
    }

    specializedInterface->setVisibility(templateSyntax->getVisibility());
    specializedInterface->setLifetimeParams(sun::ast::lifetimeParameterNames(
        templateSyntax->getLifetimeParameters()));

    {
      /**
       * Member annotations resolve in the interface's definition scope; the
       * result is registered in the requesting scope below
       */
      AnalysisContext::DeclarationScopeGuard definitionScope(context,
                                                           templateDeclaration);
      // Push a scope for type parameter bindings
      auto& parameters = context.enterTypeParamScope(
          typeParameterNames(templateSyntax->getTypeParameters()), typeArgs);
      context.registerDeclarationDefinitionScope(instanceId, &parameters);

      registerLifetimeParameters(instanceId, templateDeclaration);
      context.bindDeclarationParameterScope(instanceId, parameters);
      context.prepareDeclarationParameterScope(instanceId);

      // Add fields with substituted types
      for (const auto& field : templateSyntax->getFields()) {
        auto fieldType =
            analyzer.typeResolver().typeAnnotationToType(field.type);
        auto id = context.declarationRegistry().registerDeclaration(
            DeclarationKind::Field, field.name, instanceId,
            context.analysisSession()
                .declarationRegistry.getDeclarationRecord(instanceId)
                .module,
            {},
            context.declarationRegistry().getDeclarationId(field.declaration));
        context.registerDeclarationDefinitionScope(id, &context.currentScope());
        specializedInterface->addField(field.name, fieldType, id).visibility =
            field.visibility;
      }

      // Add methods with substituted types
      for (const auto& methodDecl : templateSyntax->getMethods()) {
        const PrototypeAST& proto = methodDecl.function->getProto();

        auto& declarations = context.declarationRegistry();
        auto methodId = declarations.registerDeclaration(
            DeclarationKind::Function, proto.getName(), instanceId,
            declarations.getDeclarationRecord(instanceId).module, {},
            context.declarationRegistry().getDeclarationId(proto));
        context.registerDeclarationDefinitionScope(methodId,
                                                   &context.currentScope());
        AnalysisContext::ScopeSwitchGuard methodScope(context,
                                                    &context.currentScope());
        std::vector<TypePtr> methodArguments;
        std::vector<DeclarationId> methodBinders;
        for (size_t i = 0; i < proto.getTypeParameters().size(); ++i) {
          const auto& parameter = proto.getTypeParameters()[i];
          auto binder = declarations.registerDeclaration(
              DeclarationKind::TypeParameter, parameter.name, methodId,
              declarations.getDeclarationRecord(instanceId).module, {},
              context.declarationRegistry()
                  .getSourceDeclaration(proto)
                  .getTypeParameters()
                  .at(i));
          // Cloned method registration reuses the binders retained on this
          // record.
          methodBinders.push_back(binder);
          context.registerDeclarationDefinitionScope(binder,
                                                     &context.currentScope());
          methodArguments.push_back(sun::semantic_analysis::makeTypeParameter(
              parameter, declarations, binder));
        }
        declarations.setTypeParameters(methodId, std::move(methodBinders));
        context.enterTypeParamScope(proto.getTypeParameterNames(),
                                    methodArguments);

        // Get return type with substitution
        TypePtr returnType;
        if (proto.getReturnType()) {
          returnType = analyzer.typeResolver().typeAnnotationToType(
              *proto.getReturnType());
        } else {
          returnType = Types::Void();
        }

        // Get parameter types with substitution
        std::vector<TypePtr> paramTypes;
        for (const auto& [argName, argType] : proto.getArgs()) {
          paramTypes.push_back(
              analyzer.typeResolver().typeAnnotationToType(argType));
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
              parameter.constraint
                  ? analyzer.typeResolver().typeAnnotationToType(
                        parameter.constraint->toAnnotation())
                  : nullptr);
        }
        method.visibility = methodVisibility(*methodDecl.function);
        method.isConst = methodDecl.isConst;
        method.isUnsafe = methodDecl.function->getProto().isUnsafeMethod();
        method.canThrow = methodDecl.function->getProto().canThrow();
      }

      analyzer.interfaces().mergeInterfaceParent(*specializedInterface,
                                                 *templateSyntax);
      if (!mentionsTypeParameter(specializedInterface)) {
        auto receiverId = context.declarationRegistry().registerDeclaration(
            DeclarationKind::Class, "__interface_receiver", instanceId,
            context.analysisSession()
                .declarationRegistry.getDeclarationRecord(instanceId)
                .module,
            {}, instanceId, "interface-receiver");
        context.registerDeclarationDefinitionScope(receiverId,
                                                   &context.currentScope());
        auto receiver = context.types()->getClass(receiverId);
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
        for (const auto& declaration : templateSyntax->getMethods()) {
          const auto& original = *declaration.function;
          const sun::types::InterfaceMethod* member = nullptr;
          for (const auto& candidate : specializedInterface->getMethods()) {
            if (context.analysisSession()
                    .declarationRegistry
                    .getDeclarationRecord(candidate.declarationId)
                    .generatedOrigin ==
                context.declarationRegistry().getDeclarationId(original)) {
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
          context.expressionFacts().clearTree(*function);
          context.declarationRegistry().setDeclarationId(*(function),
                                                         member->declarationId);
          analyzer.prepareGenerated(*function, instanceId, &original);
          context.prepareDeclarationParameterScope(member->declarationId);
          context.bindDeclarationSyntax(member->declarationId, function.get());
          auto& proto = const_cast<PrototypeAST&>(function->getProto());
          context.declarationNames().setName(
              proto, context.declarationNames().name(original.getProto()));
          context.setCallableParamTypes(
              context.analysisSession().declarationRegistry.getDeclarationId(
                  proto),
              member->paramTypes);
          context.setCallableReturnType(
              context.analysisSession().declarationRegistry.getDeclarationId(
                  proto),
              member->returnType);
          function->setPrecompiled(false);
          retainSyntax(context.declarationRegistry().getDeclarationId(original),
                       member->declarationId, function);
          if (declaration.hasDefaultImpl && !function->getProto().isGeneric()) {
            queueSpecialization(analyzer, member->declarationId, receiver,
                                true);
          }
        }
      }

      // Pop the scope
      context.exitScope();
    }

    analyzer.declarations().prepareMethodDeclarations(specializedInterface);
    analyzer.declarations().prepareInterfaceDeclaration(specializedInterface,
                                                        *templateSyntax);
    return specializedInterface;
  } catch (...) {
    if (instanceId) {
      entries_.at(instanceId).failure = std::current_exception();
    }
    throw;
  }
}

// -------------------------------------------------------------------
// Generic enum instantiation (monomorphization, mirrors generic classes):
// resolve each variant's payload annotations under the type parameter
// bindings and register the specialized EnumType. Specializations are
// recorded on the template AST, like other generic ASTs.
// -------------------------------------------------------------------

std::shared_ptr<sun::types::EnumType>
GenericSpecializer::instantiateGenericEnum(
    SemanticAnalyzer& analyzer, const std::string& baseName,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  const auto templateDeclaration = context.lookupGenericEnum(baseName);
  return templateDeclaration
             ? instantiateGenericEnum(analyzer, templateDeclaration, typeArgs)
             : nullptr;
}

std::shared_ptr<sun::types::EnumType>
GenericSpecializer::instantiateGenericEnum(
    SemanticAnalyzer& analyzer, DeclarationId templateDeclaration,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  DeclarationId instanceId;
  try {
    auto& context = getContext(analyzer);
    const auto* templateSyntax =
        context.analysisSession()
            .getDeclarationSyntax<sun::ast::EnumDefinitionAST>(
                templateDeclaration);
    if (!templateSyntax) {
      logAndThrowError("Generic enum has no declaration");
    }
    const auto& templateName =
        context.analysisSession().getDeclarationName(templateDeclaration);
    const auto parameterCount = context.declarationRegistry()
                                    .getDeclarationRecord(templateDeclaration)
                                    .getTypeParameters()
                                    .size();

    const auto baseName = templateName.display();

    SpecializationKey key{templateDeclaration, {}, typeArgs, std::nullopt};
    instanceId = reserveSpecialization(key);
    const auto& templateBaseName = templateName.baseName;

    // Resolve unresolved payloads for template signatures, but only record
    // concrete enum specializations for code generation.
    const bool abstractShape = anyMentionsTypeParameter(typeArgs);

    if (entries_.at(instanceId).preparation != PreparationState::Reserved) {
      return context.types()->getEnum(instanceId);
    }
    SignaturePreparationGuard preparation(entries_.at(instanceId));
    if (typeArgs.size() != parameterCount) {
      logAndThrowError("Generic enum '" + baseName + "' expects " +
                       std::to_string(parameterCount) +
                       " type argument(s), got " +
                       std::to_string(typeArgs.size()));
    }
    auto specialized = context.types()->getEnum(instanceId, templateName);
    {
      AnalysisContext::DeclarationScopeGuard definitionScope(context,
                                                           templateDeclaration);
      checkTypeParameterConstraints(analyzer,
                                    templateSyntax->getTypeParameters(),
                                    typeArgs, "generic enum", baseName);
    }

    specialized->setUnderlyingType(
        Types::fromString(templateSyntax->getUnderlyingTypeName()));
    specialized->setGenericQualifiedName(templateName);
    specialized->setBaseName(templateBaseName);
    specialized->setGenericOrigin(templateBaseName, typeArgs);
    specialized->setVisibility(templateSyntax->getVisibility());
    specialized->setQualifiedName(templateName);

    {
      /**
       * Payload annotations resolve in the enum's definition scope; the result
       * is registered in the requesting scope below
       */
      AnalysisContext::DeclarationScopeGuard definitionScope(context,
                                                           templateDeclaration);
      context.enterTypeParamScope(
          typeParameterNames(templateSyntax->getTypeParameters()), typeArgs);
      context.registerDeclarationDefinitionScope(instanceId,
                                                 &context.currentScope());
      for (const auto& variant : templateSyntax->getVariants()) {
        auto variantId = context.declarationRegistry().registerDeclaration(
            DeclarationKind::Variant, variant.name, instanceId,
            context.analysisSession()
                .declarationRegistry.getDeclarationRecord(instanceId)
                .module,
            {},
            context.declarationRegistry().getDeclarationId(
                variant.declaration));
        context.registerDeclarationDefinitionScope(variantId,
                                                   &context.currentScope());
        specialized->addVariant(variant.name, variant.value, variantId);
        if (!variant.hasPayload()) {
          continue;
        }
        std::vector<TypePtr> payloadTypes;
        for (const auto& annot : variant.payloadTypes) {
          auto payloadType =
              analyzer.typeResolver().typeAnnotationToType(annot);
          // A generic enum's sole first-variant payload becomes unit for void.
          if (payloadType->isVoid() && variant.payloadTypes.size() == 1 &&
              &variant == &templateSyntax->getVariants().front()) {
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
      context.exitScope();
    }

    // Publish completed enum metadata; the type registry already owns the
    // instance.
    if (!abstractShape) {
      analyzer.declarations().prepareEnumDeclaration(specialized);
    }
    return specialized;
  } catch (...) {
    if (instanceId) {
      entries_.at(instanceId).failure = std::current_exception();
    }
    throw;
  }
}

TypePtr GenericSpecializer::genericFunctionSignature(
    SemanticAnalyzer& analyzer, DeclarationId genericInfo,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  AnalysisContext::DeclarationScopeGuard definitionScope(context, genericInfo);
  const auto& proto =
      context.analysisSession().getDeclarationPrototype(genericInfo);
  context.enterTypeParamScope(proto.getTypeParameterNames(), typeArgs);
  std::vector<TypePtr> paramTypes;
  for (const auto& [name, annot] : proto.getArgs()) {
    paramTypes.push_back(analyzer.typeResolver().typeAnnotationToType(annot));
  }
  TypePtr returnType =
      proto.getReturnType()
          ? analyzer.typeResolver().typeAnnotationToType(*proto.getReturnType())
          : Types::Void();
  context.exitScope();
  bool canThrow = proto.canThrow();
  return Types::Function(returnType, paramTypes, canThrow);
}

bool GenericSpecializer::templateStillAbstract(
    SemanticAnalyzer& analyzer, DeclarationId genericInfo,
    const std::vector<TypePtr>& typeArgs) {
  std::lock_guard lock(mutex_);
  auto& context = getContext(analyzer);
  if (anyMentionsTypeParameter(typeArgs)) {
    return true;
  }
  // A template with no type parameters of its own still cannot be
  // specialized while a type parameter it borrows from an enclosing generic
  // is unbound — `function build(args...: _params_of<T>)` inside `outer<T>`.
  const PrototypeAST* proto =
      &context.analysisSession().getDeclarationPrototype(genericInfo);
  if (!proto || !proto->hasVariadicTypeAnnotation()) {
    return false;
  }
  // `_params_of` is not a type of its own; what may still be abstract is what
  // it is applied to.
  const sun::ast::TypeAnnotation& annot = proto->getVariadicTypeAnnotation();
  if (annot.typeArguments.empty()) {
    return false;
  }

  context.enterTypeParamScope(proto->getTypeParameterNames(), typeArgs);
  bool abstract = false;
  for (const auto& arg : annot.typeArguments) {
    abstract = abstract ||
               sun::semantic_analysis::type_analysis::mentionsTypeParameter(
                   analyzer.typeResolver().typeAnnotationToType(*arg));
  }
  context.exitScope();
  return abstract;
}

}  // namespace sun::semantic_analysis
