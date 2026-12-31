#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "semantic_analysis/visibility.h"
#include "types/class_type.h"
#include "types/interface_type.h"
#include "types/lambda_type.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_cast.h"
/** Resolves interface contracts, default bodies, and class conformance. */

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/call_analysis/method_signature_set.h"
#include "semantic_analysis/declaration_rules.h"
#include "semantic_analysis/interface_analyzer.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/type_analysis/type_traits.h"
#include "support/error.h"
#include "types/type_factory.h"

using sun::ast::MemberAccessAST;
using sun::types::ClassType;
using sun::types::InterfaceField;
using sun::types::InterfaceMethod;
using sun::types::InterfaceType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/** Keeps contract comparison and dispatch-binding helpers local to this file. */
namespace {
/** Rebinds inherited borrow metadata without changing the parent's types. */
TypePtr rebindInterfaceLifetimes(
    const TypePtr& type, const std::map<std::string, std::string>& bindings) {
  /** Maps a declared parent lifetime to the child's supplied lifetime. */
  auto name = [&](const std::string& value) {
    auto found = bindings.find(value);
    return found == bindings.end() ? value : found->second;
  };
  if (auto* reference =
          dynamic_cast<const sun::types::ReferenceType*>(type.get())) {
    auto result = std::make_shared<sun::types::ReferenceType>(
        rebindInterfaceLifetimes(reference->getReferencedType(), bindings),
        reference->isMutable());
    result->setLifetimeName(name(reference->getLifetimeName()));
    auto arguments = reference->getClassLifetimeArgs();
    for (auto& argument : arguments) {
      argument = name(argument);
    }
    result->setClassLifetimeArgs(std::move(arguments));
    return result;
  }
  if (auto* lambda = dynamic_cast<const sun::types::LambdaType*>(type.get())) {
    auto parameters = lambda->getParamTypes();
    for (auto& parameter : parameters) {
      parameter = rebindInterfaceLifetimes(parameter, bindings);
    }
    auto result = std::make_shared<sun::types::LambdaType>(
        rebindInterfaceLifetimes(lambda->getReturnType(), bindings),
        std::move(parameters), lambda->canThrow(), lambda->requiresUnsafe());
    result->setHasRefCaptures(lambda->hasRefCaptures());
    result->setLifetimeName(name(lambda->getLifetimeName()));
    return result;
  }
  return type;
}

/** Compares borrow relationships that ordinary nominal equality omits. */
bool sameInterfaceLifetimes(const TypePtr& left, const TypePtr& right) {
  if (auto* a = dynamic_cast<const sun::types::ReferenceType*>(left.get())) {
    auto* b = dynamic_cast<const sun::types::ReferenceType*>(right.get());
    return b && a->getLifetimeName() == b->getLifetimeName() &&
           a->getClassLifetimeArgs() == b->getClassLifetimeArgs() &&
           sameInterfaceLifetimes(a->getReferencedType(),
                                  b->getReferencedType());
  }
  if (auto* a = dynamic_cast<const sun::types::LambdaType*>(left.get())) {
    auto* b = dynamic_cast<const sun::types::LambdaType*>(right.get());
    if (!b || a->getLifetimeName() != b->getLifetimeName() ||
        a->getParamTypes().size() != b->getParamTypes().size() ||
        !sameInterfaceLifetimes(a->getReturnType(), b->getReturnType())) {
      return false;
    }
    for (size_t i = 0; i < a->getParamTypes().size(); ++i) {
      if (!sameInterfaceLifetimes(a->getParamTypes()[i],
                                  b->getParamTypes()[i])) {
        return false;
      }
    }
  }
  return true;
}

/** Bind a requirement and its inherited declarations to one implementation.
 * For example, a child override also satisfies its parent's method slot.
 * @param classType Class whose dispatch bindings are updated.
 * @param requirement Interface method and its inherited declaration local IDs.
 * @param implementation Selected class method's declaration local ID.
 */
void bindInterfaceMethodDeclarations(ClassType& classType,
                                     const InterfaceMethod& requirement,
                                     DeclarationId implementation) {
  classType.bindInterfaceMethod(requirement.declarationId, implementation);
  for (auto inherited : requirement.inheritedDeclarations) {
    classType.bindInterfaceMethod(inherited, implementation);
  }
}

/** Check visibility, receiver constness, and effects of an implementation.
 * For example, a throwing method cannot implement a non-throwing requirement.
 * @param classDef Source used for diagnostics.
 * @param classType Class implementing the interface.
 * @param interfaceType Interface requiring the method.
 * @param interfaceMethod Required method contract.
 * @param implementation Selected class method.
 */
void validateInterfaceMethodEffects(
    const sun::ast::ClassDefinitionAST& classDef, const ClassType& classType,
    const InterfaceType& interfaceType, const InterfaceMethod& interfaceMethod,
    const sun::types::ClassMethod& implementation) {
  const auto interfaceDisplayName = interfaceType.toDisplayString();
  // A public interface member is reachable through the interface, so
  // the implementing method must be public too
  if (interfaceMethod.visibility ==
          sun::semantic_analysis::Visibility::Public &&
      implementation.visibility != sun::semantic_analysis::Visibility::Public) {
    logSemanticError("method '" + interfaceMethod.name + "' of class '" +
                         classType.getDisplayName() +
                         "' implements public member '" + interfaceDisplayName +
                         "." + interfaceMethod.name + "' and must be public",
                     classDef.getLocation());
  }
  // A const interface member may be called on a constant receiver, so
  // the implementing method must promise the same
  if (interfaceMethod.isConst && !implementation.isConst) {
    logSemanticError("method '" + interfaceMethod.name + "' of class '" +
                         classType.getDisplayName() +
                         "' implements const member '" + interfaceDisplayName +
                         "." + interfaceMethod.name +
                         "' and must be declared 'const method'",
                     classDef.getLocation());
  }
  if (implementation.isUnsafe && !interfaceMethod.isUnsafe) {
    logSemanticError("unsafe method '" + interfaceMethod.name +
                         "' cannot implement a safe interface method",
                     classDef.getLocation());
  }
  if (implementation.canThrow && !interfaceMethod.canThrow) {
    logSemanticError("throwing method '" + interfaceMethod.name +
                         "' cannot implement a non-throwing interface method",
                     classDef.getLocation());
  }
}

/** Extract the lifetime names promised by an override parameter.
 * For example, a class reference retains both its borrow and applied lifetimes.
 * @param type Parameter type whose outer lifetime contract is compared.
 * @return Lifetime names, or an empty string for types without such a contract.
 */
std::string getOverrideLifetimeContract(const TypePtr& type) {
  if (auto* lambda = sun::types::tryGetType<sun::types::LambdaType>(type)) {
    return lambda->getLifetimeName();
  }
  if (auto* reference =
          sun::types::tryGetType<sun::types::ReferenceType>(type)) {
    std::string contract = reference->getLifetimeName();
    for (const auto& applied : reference->getClassLifetimeArgs()) {
      contract += "<" + applied + ">";
    }
    return contract;
  }
  return "";
}

/** Check parameter types and the lifetime names promised by an override.
 * For example, an override must retain the requirement's named borrow lifetime.
 * @param classDef Source used for diagnostics.
 * @param classType Class implementing the interface.
 * @param interfaceType Interface requiring the method.
 * @param interfaceMethod Original method contract, including lifetime names.
 * @param implementation Selected class method.
 * @param requiredParamTypes Requirement types rebound to the candidate's
 * binders.
 */
void validateInterfaceMethodParameters(
    const sun::ast::ClassDefinitionAST& classDef, const ClassType& classType,
    const InterfaceType& interfaceType, const InterfaceMethod& interfaceMethod,
    const sun::types::ClassMethod& implementation,
    const std::vector<TypePtr>& requiredParamTypes) {
  const auto interfaceDisplayName = interfaceType.toDisplayString();
  // Verify parameter count matches
  if (implementation.paramTypes.size() != interfaceMethod.paramTypes.size()) {
    logAndThrowError("Class '" + classType.getDisplayName() + "' method '" +
                         interfaceMethod.name + "' has " +
                         std::to_string(implementation.paramTypes.size()) +
                         " parameters but interface '" + interfaceDisplayName +
                         "' requires " +
                         std::to_string(interfaceMethod.paramTypes.size()) +
                         " parameters",
                     classDef.getLocation());
  }
  // Lifetime relations are part of the contract: a caller
  // dispatching through the interface sees only the interface's
  // names, so the implementation must promise the same ties.
  // Names match verbatim - 'this is 'this, and declared names
  // match by spelling.
  // Verify each parameter type matches
  for (size_t i = 0; i < implementation.paramTypes.size(); ++i) {
    if (!implementation.paramTypes[i]->equals(*requiredParamTypes[i])) {
      logAndThrowError(
          "Class '" + classType.getDisplayName() + "' method '" +
              interfaceMethod.name + "' parameter " + std::to_string(i + 1) +
              " has type '" + implementation.paramTypes[i]->toDisplayString() +
              "' but interface '" + interfaceDisplayName + "' requires type '" +
              interfaceMethod.paramTypes[i]->toDisplayString() + "'",
          classDef.getLocation());
    }
    if (getOverrideLifetimeContract(implementation.paramTypes[i]) !=
        getOverrideLifetimeContract(interfaceMethod.paramTypes[i])) {
      logAndThrowError("Class '" + classType.getDisplayName() + "' method '" +
                           interfaceMethod.name + "' parameter " +
                           std::to_string(i + 1) +
                           " does not declare the lifetime the interface '" +
                           interfaceDisplayName +
                           "' requires - the names must "
                           "match the interface's exactly",
                       classDef.getLocation());
    }
  }
}
}  // namespace

std::shared_ptr<InterfaceType> InterfaceAnalyzer::resolveImplementedInterface(
    const sun::ast::ClassDefinitionAST& owner,
    const sun::ast::ImplementedInterfaceAST& reference) {
  try {
    return std::dynamic_pointer_cast<InterfaceType>(
        resolver_.typeAnnotationToType(
            reference.toAnnotation(owner.getLocation())));
  } catch (sun::support::SunError& error) {
    error.addContext("resolving interface '" + reference.name +
                     "' implemented by class '" + owner.getName() + "'");
    throw;
  }
}

void InterfaceAnalyzer::ensureClassInterfaces(DeclarationId declaration) {
  if (preparedTypes_.contains(declaration) ||
      preparingTypes_.contains(declaration)) {
    return;
  }
  const auto* definition =
      ctx_.programInterface().getDeclarationSyntax<ast::ClassDefinitionAST>(
          declaration);
  if (!definition || definition->isGeneric()) {
    return;
  }
  preparingTypes_.insert(declaration);
  auto finishPreparation =
      llvm::make_scope_exit([&] { preparingTypes_.erase(declaration); });
  AnalysisState::DeclarationScopeGuard scope(ctx_, declaration);
  auto classType = ctx_.types()->getClass(declaration);
  for (const auto& reference : definition->getImplementedInterfaces()) {
    auto interfaceType = resolveImplementedInterface(*definition, reference);
    if (!interfaceType) {
      logAndThrowError("Class '" + definition->getName() +
                           "' implements unknown interface '" + reference.name +
                           "'",
                       definition->getLocation());
    }
    classType->addImplementedInterface(*interfaceType);
  }
  preparedTypes_.insert(declaration);
}

void InterfaceAnalyzer::ensureInterfaceShape(DeclarationId declaration) {
  if (preparedTypes_.contains(declaration) ||
      preparingTypes_.contains(declaration)) {
    return;
  }
  auto* definition = const_cast<ast::InterfaceDefinitionAST*>(
      ctx_.programInterface().getDeclarationSyntax<ast::InterfaceDefinitionAST>(
          declaration));
  if (!definition) {
    return;
  }
  AnalysisState::DeclarationScopeGuard scope(ctx_, declaration);
  if (ctx_.isCollectingDeclarations()) {
    sema_.declarations().tryResolveDeclarationContract(*definition);
    return;
  }
  sema_.declarations().resolvePendingDeclaration(declaration);
  sema_.declarations().resolveDeclarationContract(*definition);
}

void InterfaceAnalyzer::completeInterfaceShape(DeclarationId declaration) {
  if (preparedTypes_.contains(declaration) ||
      preparingTypes_.contains(declaration)) {
    return;
  }
  auto* definition = const_cast<ast::InterfaceDefinitionAST*>(
      ctx_.programInterface().getDeclarationSyntax<ast::InterfaceDefinitionAST>(
          declaration));
  if (!definition) {
    return;
  }
  preparingTypes_.insert(declaration);
  auto finishPreparation =
      llvm::make_scope_exit([&] { preparingTypes_.erase(declaration); });
  AnalysisState::DeclarationScopeGuard scope(ctx_, declaration);
  prepareInterfaceShape(*definition);
  if (!definition->isGeneric()) {
    sema_.builder().constructInterfaceDefinition(
        ctx_.types()->getInterface(declaration), *definition);
  }
  preparedTypes_.insert(declaration);
}

void InterfaceAnalyzer::mergeInterfaceParent(
    InterfaceType& interfaceType,
    const sun::ast::InterfaceDefinitionAST& definition) {
  if (!definition.getParent()) {
    return;
  }
  const auto root = ctx_.declarationRegistry().getDeclarationId(definition);
  if (!resolvingInterfaceParents_.insert(root).second) {
    logAndThrowError(
        "Interface inheritance cycle involving '" + definition.getName() + "'",
        definition.getLocation());
  }
  std::shared_ptr<InterfaceType> parent;
  try {
    parent = std::dynamic_pointer_cast<InterfaceType>(
        resolver_.typeAnnotationToType(*definition.getParent()));
    if (!parent || parent->isGenericDefinition()) {
      logAndThrowError(
          "Interface parent must be a fully applied interface type",
          definition.getParent()->span);
    }
    if (parent->getDeclarationId() == interfaceType.getDeclarationId() ||
        preparingTypes_.contains(parent->getDeclarationId()) ||
        parent->extendsInterface(interfaceType)) {
      logAndThrowError("Interface inheritance cycle involving '" +
                           definition.getName() + "'",
                       definition.getLocation());
    }
  } catch (...) {
    resolvingInterfaceParents_.erase(root);
    throw;
  }
  resolvingInterfaceParents_.erase(root);
  const auto& lifetimeArguments = definition.getParent()->lifetimeArguments;
  if (lifetimeArguments.size() != parent->getLifetimeParams().size()) {
    logAndThrowError(
        "Interface parent has the wrong number of lifetime arguments",
        definition.getParent()->span);
  }
  std::map<std::string, std::string> lifetimeBindings;
  for (size_t i = 0; i < lifetimeArguments.size(); ++i) {
    lifetimeBindings.emplace(parent->getLifetimeParams()[i],
                             lifetimeArguments[i]);
  }
  auto fields = parent->getFields();
  for (auto& field : fields) {
    field.type = rebindInterfaceLifetimes(field.type, lifetimeBindings);
  }
  for (const auto& field : interfaceType.getFields()) {
    if (parent->getField(field.name)) {
      logAndThrowError(
          "Interface field '" + field.name + "' redeclares an inherited field",
          definition.getLocation());
    }
    fields.push_back(field);
  }
  auto methods = parent->getMethods();
  for (auto& method : methods) {
    method.returnType =
        rebindInterfaceLifetimes(method.returnType, lifetimeBindings);
    for (auto& parameter : method.paramTypes) {
      parameter = rebindInterfaceLifetimes(parameter, lifetimeBindings);
    }
  }
  for (const auto& local : interfaceType.getMethods()) {
    bool replaced = false;
    for (auto& inherited : methods) {
      if (local.name != inherited.name ||
          local.typeParameters.size() != inherited.typeParameters.size() ||
          local.paramTypes.size() != inherited.paramTypes.size()) {
        continue;
      }
      AnalysisState::ScopeSwitchGuard methodScope(ctx_, &ctx_.currentScope());
      if (!inherited.typeParameters.empty()) {
        ctx_.enterTypeParamScope(inherited.typeParameters,
                                 local.genericArguments);
      }
      bool sameParameters = true;
      for (size_t i = 0; i < local.paramTypes.size(); ++i) {
        sameParameters &= local.paramTypes[i]->equals(
            *resolver_.substituteTypeParameters(inherited.paramTypes[i]));
      }
      if (!sameParameters) {
        continue;
      }
      bool sameContract =
          sameInterfaceLifetimes(local.returnType, inherited.returnType);
      for (size_t i = 0; i < local.paramTypes.size(); ++i) {
        sameContract &= sameInterfaceLifetimes(local.paramTypes[i],
                                               inherited.paramTypes[i]);
      }
      for (size_t i = 0; i < local.genericArguments.size(); ++i) {
        const auto& a = local.genericConstraints.at(i);
        const auto& b = inherited.genericConstraints.at(i);
        const bool sameTrait = a && b && a->isTypeParameter() &&
                               b->isTypeParameter() &&
                               type_analysis::isTypeTrait(a->toString()) &&
                               a->toString() == b->toString();
        sameContract &=
            (!a && !b) || sameTrait ||
            (a && b && a->equals(*resolver_.substituteTypeParameters(b)));
      }
      if (!sameContract ||
          !local.returnType->equals(
              *resolver_.substituteTypeParameters(inherited.returnType)) ||
          local.visibility != inherited.visibility ||
          local.isConst != inherited.isConst ||
          local.isUnsafe != inherited.isUnsafe ||
          (local.canThrow && !inherited.canThrow)) {
        logAndThrowError("Interface method '" + local.name +
                             "' changes its inherited contract",
                         definition.getLocation());
      }
      ctx_.requireAccessible(methodRef(*parent, inherited),
                             definition.getLocation());
      auto aliases = inherited.inheritedDeclarations;
      aliases.push_back(inherited.declarationId);
      inherited = local;
      inherited.inheritedDeclarations = std::move(aliases);
      replaced = true;
      break;
    }
    if (!replaced) {
      methods.push_back(local);
    }
  }
  interfaceType.setInheritedShape(parent, std::move(fields),
                                  std::move(methods));
}

void InterfaceAnalyzer::inheritInterfaceFields(
    const sun::ast::ClassDefinitionAST& classDef,
    std::shared_ptr<ClassType> classType) {
  for (const auto& ifaceRef : classDef.getImplementedInterfaces()) {
    auto interfaceType = resolveImplementedInterface(classDef, ifaceRef);
    if (!interfaceType) {
      logAndThrowError("Class '" + classDef.getName() +
                           "' implements unknown interface '" + ifaceRef.name +
                           "'",
                       classDef.getLocation());
    }
    std::string interfaceDisplayName = interfaceType->toDisplayString();

    // Add interface fields to class (interface fields are inherited)
    for (const auto& field : interfaceType->getFields()) {
      // Check if class already has this field
      const sun::types::ClassField* existingField =
          classType->getField(field.name);
      if (existingField) {
        // Field already declared in class - verify type matches
        if (!existingField->type->equals(*field.type)) {
          logAndThrowError(
              "Class '" + classDef.getName() + "' declares field '" +
                  field.name + "' with type '" +
                  existingField->type->toDisplayString() + "' but interface '" +
                  interfaceDisplayName + "' requires type '" +
                  field.type->toDisplayString() + "'",
              classDef.getLocation());
        }
        continue;
      }
      // Add interface field to class with the interface's visibility
      const auto owner = classType->getDeclarationId();
      auto id = ctx_.prepareProgramInterface()
                    .declarationRegistry.registerDeclaration(
                        DeclarationKind::Field, field.name, owner,
                        ctx_.programInterface()
                            .declarationRegistry
                            .getDeclarationRecord(field.declarationId)
                            .module,
                        {}, field.declarationId);
      classType->addField(field.name, field.type, id).visibility =
          field.visibility;
    }

    // Record the implementation now (conformance is validated after the
    // class body is analyzed) so `throw`/interface conversions on this class
    // work in any body analyzed before its definition is reached
    classType->addImplementedInterface(*interfaceType);
  }
}

void InterfaceAnalyzer::validateInterfaceImplementation(
    const sun::ast::ClassDefinitionAST& classDef,
    std::shared_ptr<ClassType> classType) {
  for (const auto& interfaceType : collectImplementedInterfaces(classDef)) {
    validateInterfaceMethods(classDef, *classType, *interfaceType);
    classType->addImplementedInterface(*interfaceType);
  }
}

std::vector<std::shared_ptr<InterfaceType>>
InterfaceAnalyzer::collectImplementedInterfaces(
    const sun::ast::ClassDefinitionAST& classDef) {
  std::vector<std::shared_ptr<InterfaceType>> interfaces;
  for (const auto& reference : classDef.getImplementedInterfaces()) {
    if (auto type = resolveImplementedInterface(classDef, reference)) {
      interfaces.push_back(std::move(type));
    }
  }
  std::vector<std::shared_ptr<InterfaceType>> selected;
  for (const auto& interfaceType : interfaces) {
    const bool inherited = std::any_of(
        interfaces.begin(), interfaces.end(),
        /** Prefer the explicitly implemented child over its ancestor. */
        [&](const auto& other) {
          return !other->equals(*interfaceType) &&
                 other->extendsInterface(*interfaceType);
        });
    if (!inherited) {
      selected.push_back(interfaceType);
    }
  }
  return selected;
}

void InterfaceAnalyzer::validateInterfaceMethods(
    const sun::ast::ClassDefinitionAST& classDef, ClassType& classType,
    const InterfaceType& interfaceType) {
  for (const auto& requirement : interfaceType.getMethods()) {
    const auto match =
        findInterfaceMethodImplementation(classDef, classType, requirement);
    if (!match.method) {
      if (!requirement.hasDefaultImpl) {
        logAndThrowError("Class '" + classType.getDisplayName() +
                             "' does not implement required method '" +
                             requirement.name + "' from interface '" +
                             interfaceType.toDisplayString() + "'",
                         classDef.getLocation());
      }
      addInterfaceDefaultMethod(classDef, classType, requirement);
      continue;
    }
    if (match.method->defaultImplementation && requirement.hasDefaultImpl &&
        match.method->defaultImplementation != requirement.declarationId) {
      logAndThrowError("Conflicting interface defaults for method '" +
                           requirement.name + "'; implement it explicitly",
                       classDef.getLocation());
    }
    bindInterfaceMethodDeclarations(classType, requirement,
                                    match.method->declarationId);
    validateInterfaceMethodEffects(classDef, classType, interfaceType,
                                   requirement, *match.method);
    validateInterfaceMethodReturnType(classDef, classType, interfaceType,
                                      requirement, match);
    validateInterfaceMethodParameters(classDef, classType, interfaceType,
                                      requirement, *match.method,
                                      match.requiredParamTypes);
  }
}

InterfaceAnalyzer::InterfaceMethodMatch
InterfaceAnalyzer::findInterfaceMethodImplementation(
    const sun::ast::ClassDefinitionAST& classDef, const ClassType& classType,
    const InterfaceMethod& interfaceMethod) {
  InterfaceMethodMatch match;
  match.requiredReturnType = interfaceMethod.returnType;
  match.requiredParamTypes = interfaceMethod.paramTypes;
  for (const auto& classMethod : classDef.getMethods()) {
    const auto& proto = classMethod.function->getProto();
    if (proto.getName() != interfaceMethod.name ||
        proto.getTypeParameters().size() !=
            interfaceMethod.typeParameters.size()) {
      continue;
    }

    match.requiredReturnType = interfaceMethod.returnType;
    match.requiredParamTypes = interfaceMethod.paramTypes;
    // Corresponding generic method parameters have different identities.
    // Compare the requirement after binding its parameters to this
    // candidate's.
    AnalysisState::ScopeSwitchGuard candidateScope(ctx_, &ctx_.currentScope());
    if (!interfaceMethod.typeParameters.empty()) {
      std::vector<TypePtr> parameters;
      for (size_t i = 0; i < proto.getTypeParameters().size(); ++i) {
        parameters.push_back(sun::semantic_analysis::makeTypeParameter(
            proto.getTypeParameters()[i],
            ctx_.prepareProgramInterface().declarationRegistry,
            ctx_.declarationRegistry()
                .getSourceDeclaration(proto)
                .getTypeParameters()
                .at(i)));
      }
      ctx_.enterTypeParamScope(interfaceMethod.typeParameters, parameters);
      match.requiredReturnType =
          resolver_.substituteTypeParameters(match.requiredReturnType);
      for (auto& type : match.requiredParamTypes) {
        type = resolver_.substituteTypeParameters(type);
      }
    }
    auto* candidate = classType.getMethodForArgs(interfaceMethod.name,
                                                 match.requiredParamTypes);
    if (candidate && candidate->declarationId ==
                         ctx_.declarationRegistry().getDeclarationId(proto)) {
      match.method = candidate;
      break;
    }
  }
  if (!match.method) {
    const auto* previous = classType.getMethodForArgs(interfaceMethod.name,
                                                      match.requiredParamTypes);
    if (previous && previous->defaultImplementation) {
      match.method = previous;
    }
  }
  return match;
}

void InterfaceAnalyzer::validateInterfaceMethodReturnType(
    const sun::ast::ClassDefinitionAST& classDef, ClassType& classType,
    const InterfaceType& interfaceType, const InterfaceMethod& interfaceMethod,
    const InterfaceMethodMatch& match) {
  const auto interfaceDisplayName = interfaceType.toDisplayString();
  // Verify return type matches. A class return where the interface
  // declares an interface type it implements is accepted (IIterable's
  // iter() returns the concrete iterator), but such a method cannot be
  // dispatched through a fat pointer, so the class is not convertible
  // to this interface.
  bool isReturnCompatible =
      !match.method->returnType || !match.requiredReturnType ||
      match.method->returnType->equals(*match.requiredReturnType);
  if (!isReturnCompatible && match.requiredReturnType->isInterface() &&
      match.method->returnType->isClass()) {
    auto* required =
        static_cast<const InterfaceType*>(match.requiredReturnType.get());
    auto* returned =
        static_cast<const ClassType*>(match.method->returnType.get());
    ensureClassInterfaces(returned->getDeclarationId());
    if (returned->implementsInterface(*required)) {
      isReturnCompatible = true;
      classType.markStaticOnlyInterface(interfaceType);
      for (auto ancestor = interfaceType.getParent(); ancestor;
           ancestor = ancestor->getParent()) {
        for (const auto& requirement : ancestor->getMethods()) {
          if (requirement.declarationId == interfaceMethod.declarationId ||
              std::find(interfaceMethod.inheritedDeclarations.begin(),
                        interfaceMethod.inheritedDeclarations.end(),
                        requirement.declarationId) !=
                  interfaceMethod.inheritedDeclarations.end()) {
            classType.markStaticOnlyInterface(*ancestor);
          }
        }
      }
    }
  }
  if (!isReturnCompatible) {
    logAndThrowError("Class '" + classType.getDisplayName() + "' method '" +
                         interfaceMethod.name + "' has return type '" +
                         match.method->returnType->toDisplayString() +
                         "' but interface '" + interfaceDisplayName +
                         "' requires return type '" +
                         match.requiredReturnType->toDisplayString() + "'",
                     classDef.getLocation());
  }
}

void InterfaceAnalyzer::addInterfaceDefaultMethod(
    const sun::ast::ClassDefinitionAST& classDef, ClassType& classType,
    const InterfaceMethod& interfaceMethod) {
  // Add the default method to the class type so it can be found during
  // lookup (preserve generic type parameters)
  auto& method = classType.addMethod(
      interfaceMethod.name, interfaceMethod.returnType,
      interfaceMethod.paramTypes, false, interfaceMethod.typeParameters);
  method.declarationId =
      ctx_.prepareProgramInterface().declarationRegistry.registerDeclaration(
          DeclarationKind::Function, interfaceMethod.name,
          classType.getDeclarationId(),
          ctx_.programInterface()
              .declarationRegistry
              .getDeclarationRecord(classType.getDeclarationId())
              .module,
          {}, interfaceMethod.declarationId);
  if (method.name == "deinit") {
    classType.setDeinitializer(method.declarationId);
  }
  method.defaultImplementation = interfaceMethod.declarationId;
  prepareInterfaceDefaultBody(classDef, classType, interfaceMethod, method);
  bindInterfaceMethodDeclarations(classType, interfaceMethod,
                                  method.declarationId);
  method.visibility = interfaceMethod.visibility;
  method.isConst = interfaceMethod.isConst;
  method.isUnsafe = interfaceMethod.isUnsafe;
  method.canThrow = interfaceMethod.canThrow;
  ctx_.currentScope().declareFunction(
      ctx_, interfaceMethod.name, method.declarationId, ctx_.currentLocation());
}

void InterfaceAnalyzer::prepareInterfaceDefaultBody(
    const sun::ast::ClassDefinitionAST& classDef, const ClassType& classType,
    const InterfaceMethod& interfaceMethod,
    const sun::types::ClassMethod& method) {
  // Defaults are checked against the concrete receiver. This keeps
  // inherited field offsets and calls to overridden methods correct.
  const auto* original =
      ctx_.programInterface().getDeclarationSyntax<sun::ast::FunctionAST>(
          interfaceMethod.declarationId);
  if (!original || !original->hasBody() ||
      (classDef.isPrecompiled() && !interfaceMethod.isGeneric())) {
    return;
  }
  auto copy = original->clone();
  auto function = std::unique_ptr<sun::ast::FunctionAST>(
      static_cast<sun::ast::FunctionAST*>(copy.release()));
  ctx_.expressionFacts().clearTree(*function);
  ctx_.declarationRegistry().setDeclarationId(*function, method.declarationId);
  sema_.prepareGenerated(*function, classType.getDeclarationId(), original);
  ctx_.prepareProgramInterface().bindDeclarationSyntax(method.declarationId,
                                                       function.get());
  auto& proto = const_cast<sun::ast::PrototypeAST&>(function->getProto());
  ctx_.declarationNames().setName(
      proto, ctx_.declarationNames().name(classDef).memberNamed(method.name));
  ctx_.prepareProgramInterface().setCallableParamTypes(method.declarationId,
                                                       method.paramTypes);
  ctx_.prepareProgramInterface().setCallableReturnType(method.declarationId,
                                                       method.returnType);
  ctx_.prepareProgramInterface().registerDeclarationDefinitionScope(
      method.declarationId,
      ctx_.programInterface().getDeclarationDefinitionScope(
          interfaceMethod.declarationId));
  ctx_.prepareProgramInterface().prepareDeclarationParameterScope(
      method.declarationId);
  function->setPrecompiled(false);
  const_cast<sun::ast::ClassDefinitionAST&>(classDef)
      .getMutableMethods()
      .push_back({std::move(function), false, interfaceMethod.isConst});
}

void InterfaceAnalyzer::prepareInterfaceShape(
    sun::ast::InterfaceDefinitionAST& interfaceDef) {
  const QualifiedName& qualifiedInterface =
      ctx_.declarationNames().name(interfaceDef);
  std::string interfaceName = qualifiedInterface.lookupName();

  ctx_.currentScope().registerTypeDeclaration(
      interfaceDef.getName(),
      ctx_.declarationRegistry().getDeclarationId(interfaceDef), "interface",
      interfaceDef.getLocation());

  // Validate interface name
  validateNotReserved(interfaceDef.getName(), "Interface name",
                      interfaceDef.getLocation());

  // Validate field names and reject duplicates, on the same terms as classes:
  // a name-only comparison, ahead of the generic early-return below.
  validateFieldNames(interfaceDef.getFields(), "Interface field name",
                     "interface '" + interfaceDef.getName() + "'");

  // Validate method names
  for (const auto& methodDecl : interfaceDef.getMethods()) {
    const std::string& methodName = methodDecl.function->getProto().getName();
    validateNotReserved(methodName, "Interface method name",
                        methodDecl.function->getLocation());
  }

  // Validate member lifetimes in the interface's lexical parameter scope.
  rejectDuplicateLifetimes(interfaceDef.getLifetimeParameters(),
                           " on interface '" + interfaceDef.getName() + "'");
  auto* parameterScope =
      ctx_.prepareProgramInterface().prepareDeclarationParameterScope(
          ctx_.declarationRegistry().getDeclarationId(interfaceDef));
  {
    AnalysisState::ScopeSwitchGuard parameters(ctx_, parameterScope);
    if (interfaceDef.getParent()) {
      sema_.declarations().checkAnnotationLifetimes(*interfaceDef.getParent(),
                                                    interfaceDef.getLocation());
    }
    for (const auto& field : interfaceDef.getFields()) {
      ctx_.prepareProgramInterface().registerDeclarationDefinitionScope(
          ctx_.declarationRegistry().getDeclarationId(field.declaration),
          &ctx_.currentScope());
      sema_.declarations().checkAnnotationLifetimes(field.type, field.location);
    }
    for (const auto& methodDecl : interfaceDef.getMethods()) {
      ctx_.prepareProgramInterface().registerDeclarationDefinitionScope(
          ctx_.declarationRegistry().getDeclarationId(*methodDecl.function),
          parameterScope);
      sema_.declarations().checkSignatureLifetimes(
          methodDecl.function->getProto(), methodDecl.function->getLocation());
    }
  }

  // Handle generic interfaces differently
  if (interfaceDef.isGeneric()) {
    // Create a generic interface type (for type checking generic
    // references)
    auto interfaceType = ctx_.types()->getGenericInterface(
        ctx_.declarationRegistry().getDeclarationId(interfaceDef),
        qualifiedInterface, interfaceDef.getTypeParameterNames());
    interfaceType->setVisibility(interfaceDef.getVisibility());
    interfaceType->setQualifiedName(qualifiedInterface);

    if (interfaceDef.getParent()) {
      std::vector<TypePtr> arguments;
      for (size_t i = 0; i < interfaceDef.getTypeParameters().size(); ++i) {
        arguments.push_back(sun::semantic_analysis::makeTypeParameter(
            interfaceDef.getTypeParameters()[i],
            ctx_.prepareProgramInterface().declarationRegistry,
            ctx_.declarationRegistry()
                .getSourceDeclaration(interfaceDef)
                .getTypeParameters()
                .at(i)));
      }
      specializer_.instantiateGenericInterface(
          sema_, ctx_.declarationNames().name(interfaceDef).lookupName(),
          arguments);
    }
    ctx_.expressionFacts().setExpressionType(interfaceDef, Types::Void());
    return;
  }

  // Non-generic interface: create the interface type directly
  auto interfaceType = ctx_.types()->getInterface(
      ctx_.declarationRegistry().getDeclarationId(interfaceDef),
      qualifiedInterface);
  interfaceType->setLifetimeParams(
      sun::ast::lifetimeParameterNames(interfaceDef.getLifetimeParameters()));
  // Store the user-written base name for error messages
  if (interfaceName != interfaceDef.getName()) {
    interfaceType->setBaseName(interfaceDef.getName());
  }
  interfaceType->setVisibility(interfaceDef.getVisibility());
  interfaceType->setQualifiedName(qualifiedInterface);

  // Add fields to the interface type and pseudo-class
  for (const auto& field : interfaceDef.getFields()) {
    TypePtr fieldType = resolver_.typeAnnotationToType(field.type);
    interfaceType
        ->addField(
            field.name, fieldType,
            ctx_.declarationRegistry().getDeclarationId(field.declaration))
        .visibility = field.visibility;
  }

  // Add methods to the interface type, rejecting duplicate signatures.
  MethodSignatureSet methodSignatures(ctx_, resolver_);
  for (const auto& methodDecl : interfaceDef.getMethods()) {
    // Get method signature info (pure computation)
    CallableInputs methodInfo =
        sema_.declarations().resolveCallableInputs(*methodDecl.function);
    PrototypeAST& proto =
        const_cast<PrototypeAST&>(methodDecl.function->getProto());

    if (!methodSignatures.insert(proto, methodInfo.paramTypes)) {
      logAndThrowError(
          "Interface method '" + proto.getName() + "' is already defined",
          methodDecl.function->getLocation());
    }
    // Add method to interface type (include generic type parameters)
    auto& method = interfaceType->addMethod(
        proto.getName(), methodInfo.returnType, methodInfo.paramTypes,
        methodDecl.hasDefaultImpl, proto.getTypeParameterNames());
    method.declarationId = ctx_.declarationRegistry().getDeclarationId(proto);
    for (size_t i = 0; i < proto.getTypeParameters().size(); ++i) {
      method.genericArguments.push_back(
          sun::semantic_analysis::makeTypeParameter(
              proto.getTypeParameters()[i],
              ctx_.prepareProgramInterface().declarationRegistry,
              ctx_.declarationRegistry()
                  .getSourceDeclaration(proto)
                  .getTypeParameters()
                  .at(i)));
    }
    {
      AnalysisState::ScopeSwitchGuard constraints(ctx_, &ctx_.currentScope());
      ctx_.enterTypeParamScope(method.typeParameters, method.genericArguments);
      for (const auto& parameter : proto.getTypeParameters()) {
        method.genericConstraints.push_back(
            parameter.constraint ? resolver_.typeAnnotationToType(
                                       parameter.constraint->toAnnotation())
                                 : nullptr);
      }
    }
    method.visibility =
        sun::semantic_analysis::methodVisibility(*methodDecl.function);
    method.isConst = methodDecl.isConst;
    method.isUnsafe = methodDecl.function->getProto().isUnsafeMethod();
    method.canThrow = proto.canThrow();
  }

  mergeInterfaceParent(*interfaceType, interfaceDef);
}

void InterfaceAnalyzer::analyzeInterfaceDefinition(
    sun::ast::InterfaceDefinitionAST& interfaceDef) {
  auto id = ctx_.declarationRegistry().getDeclarationId(interfaceDef);
  if (!ctx_.programInterface().getDeclarationConstruction(id).definitionScope) {
    ctx_.prepareProgramInterface().registerDeclarationDefinitionScope(
        id, &ctx_.currentScope());
  }
  ensureInterfaceShape(id);
  if (!analyzedInterfaceBodies_.insert(id).second) {
    return;
  }
  ctx_.expressionFacts().setExpressionType(interfaceDef, Types::Void());
  if (interfaceDef.isGeneric()) {
    return;
  }
  auto interfaceType = ctx_.types()->getInterface(id);
  sema_.builder().constructInterfaceDefinition(interfaceType, interfaceDef);
  const auto& qualifiedInterface = ctx_.declarationNames().name(interfaceDef);
  auto pseudoClass = createInterfaceReceiver(interfaceDef, interfaceType);
  // Enter Interface scope to contain method scopes
  ctx_.enterInterfaceScope(qualifiedInterface);

  // Analyze default method bodies
  for (const auto& methodDecl : interfaceDef.getMethods()) {
    if (methodDecl.hasDefaultImpl) {
      // Set pseudo-class as ctx_.getCurrentClass() so 'this' works
      auto savedClass = ctx_.getCurrentClass();
      ctx_.setCurrentClass(pseudoClass);

      // Analyze the method body
      sema_.analyzeTemplateBody(*methodDecl.function);

      // Restore original ctx_.getCurrentClass()
      ctx_.setCurrentClass(savedClass);
    }
  }

  ctx_.exitScope();  // Interface scope
}

std::shared_ptr<sun::types::ClassType>
InterfaceAnalyzer::createInterfaceReceiver(
    const sun::ast::InterfaceDefinitionAST& interfaceDef,
    const std::shared_ptr<InterfaceType>& interfaceType) {
  const auto id = ctx_.declarationRegistry().getDeclarationId(interfaceDef);
  auto pseudoId =
      ctx_.prepareProgramInterface().declarationRegistry.registerDeclaration(
          DeclarationKind::Class, "__interface_" + interfaceDef.getName(), id,
          ctx_.programInterface()
              .declarationRegistry.getDeclarationRecord(id)
              .module,
          {}, id, "interface-receiver");
  auto pseudoClass = ctx_.types()->getClass(pseudoId);
  for (const auto& field : interfaceType->getFields()) {
    pseudoClass->addField(field.name, field.type, field.declarationId)
        .visibility = field.visibility;
  }
  for (const auto& method : interfaceType->getMethods()) {
    auto& member =
        pseudoClass->addMethod(method.name, method.returnType,
                               method.paramTypes, false, method.typeParameters);
    member.declarationId = method.declarationId;
    member.visibility = method.visibility;
    member.isConst = method.isConst;
    member.isUnsafe = method.isUnsafe;
    member.canThrow = method.canThrow;
  }
  return pseudoClass;
}

TypePtr InterfaceAnalyzer::resolveInterfaceMemberType(
    const MemberAccessAST& memberAccess, const TypePtr& objectType,
    const std::string& memberName) {
  const auto* ifaceType =
      static_cast<const sun::types::InterfaceType*>(objectType.get());

  // Check for field
  const InterfaceField* field =
      ctx_.accessibleField(*ifaceType, memberName, memberAccess.getLocation());
  if (field) {
    ctx_.expressionFacts().setTarget(memberAccess, field->declarationId);
    return field->type;
  }

  // Check for method
  const InterfaceMethod* method =
      ctx_.accessibleMethod(*ifaceType, memberName, memberAccess.getLocation());
  if (method) {
    ctx_.expressionFacts().setTarget(memberAccess, method->declarationId);
    return Types::Function(method->returnType, method->paramTypes,
                           method->canThrow, method->isUnsafe);
  }

  logAndThrowError("Unknown member '" + memberName + "' on interface '" +
                       ifaceType->toDisplayString() + "'",
                   memberAccess.getLocation());
}

}  // namespace sun::semantic_analysis
