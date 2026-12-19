/** @file Constructs semantic declaration records during source and generic
 * analysis. */

#include <algorithm>
#include <cstddef>
#include <vector>

#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/lambda_ast.h"
#include "ast/member_access_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/prototype_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/capture.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/program/builder/call_inputs.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/declarations/alias_declaration_record.h"
#include "semantic_analysis/program/declarations/callable_declaration_record.h"
#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/declarations/declaration_record.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/declarations/enum_declaration_record.h"
#include "semantic_analysis/program/declarations/field_declaration_record.h"
#include "semantic_analysis/program/declarations/function_declaration_record.h"
#include "semantic_analysis/program/declarations/interface_declaration_record.h"
#include "semantic_analysis/program/declarations/lambda_declaration_record.h"
#include "semantic_analysis/program/declarations/lifetime_kind.h"
#include "semantic_analysis/program/declarations/lifetime_parameter_declaration_record.h"
#include "semantic_analysis/program/declarations/module_declaration_record.h"
#include "semantic_analysis/program/declarations/parameter_declaration_record.h"
#include "semantic_analysis/program/declarations/specialization.h"
#include "semantic_analysis/program/declarations/template_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/capture_mode.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "serialization/ast_serializer.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/interface_type.h"
#include "types/type_factory.h"

/** Resolves declarations and constructs owned semantic operations. */
namespace sun::semantic_analysis::program {
using ast::ExprAST;

DeclarationId SemanticUnitBuilder::reserveSemanticDeclaration(
    DeclarationId id) {
  const bool inserted = construction_.declarations.insert(id).second;
  if (inserted) {
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(id);
    const auto& identitySource =
        sourceContext().declarationRegistry().getSourceDeclaration(id);
    // Recursive type arguments may refer to this declaration while its
    // specialization metadata is still being constructed.
    this->reserveDeclaration(id);
    if (identitySource.specialization) {
      const auto& selected = *identitySource.specialization;
      program::Specialization key;
      ensureImportedDeclaration(selected.source);
      key.origin = reserveSemanticDeclaration(selected.source);
      key.enclosing = selected.enclosing
                          ? reserveSemanticDeclaration(selected.enclosing)
                          : DeclarationId{};
      for (const auto& argument : selected.arguments) {
        key.arguments.push_back(type(argument));
      }
      if (selected.variadic) {
        key.variadic.emplace();
        for (const auto& argument : *selected.variadic) {
          key.variadic->push_back(type(argument));
        }
      }
      this->reserveSpecialization(key, id);
    } else {
      this->reserveDeclaration(id);
    }
    if (sourceContext().declarationRegistry().getSourceKind(id) ==
        semantic_analysis::DeclarationKind::Module) {
      // An imported nested module can retain a canonical parent that is not
      // present in the syntax exposed under the caller's import alias.
      auto& record = selectDeclaration<program::ModuleDeclarationRecord>(
          construction_.modules, id);
      record.name = identity.name;
      record.bundleHash = identity.bundleHash;
      record.owner = identity.owner ? reserveSemanticDeclaration(identity.owner)
                                    : DeclarationId{};
      record.module = identity.module
                          ? reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
      if (identitySource.astNode) {
        record.origins = {origin(identitySource.astNode->getLocation())};
      } else {
        record.definition = program::DefinitionKind::Imported;
      }
    }
  }
  return id;
}

void SemanticUnitBuilder::lifetimeParameters(
    const ast::PrototypeAST& proto, program::CallableDeclarationRecord& record,
    DeclarationId owner) {
  for (size_t i = 0; i < proto.getLifetimeParameters().size(); ++i) {
    program::LifetimeParameterDeclarationRecord parameter;
    parameter.name = proto.getLifetimeParameters()[i].name;
    parameter.owner = owner;
    parameter.module = record.module;
    parameter.origins = record.origins;
    const auto id =
        reserveSemanticDeclaration(sourceContext()
                                       .declarationRegistry()
                                       .getDeclarationIdentity(proto)
                                       .lifetimeParameters.at(i));
    this->defineDeclaration(id, parameter);
    record.lifetimeParameters.push_back(id);
  }
}

template <typename Syntax, typename Record>
void SemanticUnitBuilder::classLifetimes(const Syntax& syntax, Record& record,
                                         DeclarationId owner) {
  if (auto found = construction_.classLifetimeScopes.find(owner.index());
      found != construction_.classLifetimeScopes.end()) {
    record.lifetimeParameters = found->second;
    return;
  }
  for (size_t index = 0; index < syntax.getLifetimeParameters().size();
       ++index) {
    program::LifetimeParameterDeclarationRecord parameter;
    parameter.name = syntax.getLifetimeParameters()[index].name;
    parameter.owner = owner;
    parameter.module = record.module;
    parameter.origins = record.origins;
    const auto id =
        reserveSemanticDeclaration(sourceContext()
                                       .declarationRegistry()
                                       .getDeclarationIdentity(syntax)
                                       .lifetimeParameters.at(index));
    this->defineDeclaration(id, parameter);
    record.lifetimeParameters.push_back(id);
  }
  construction_.classLifetimeScopes.emplace(owner.index(),
                                            record.lifetimeParameters);
}

void SemanticUnitBuilder::beginDeclarationsConstruction(
    const ast::BlockExprAST& block, bool imported) {
  if (!constructionEnabled()) {
    return;
  }
  for (const auto& expression : block.getBody()) {
    beginDeclarationConstruction(*expression, imported);
  }
}

void SemanticUnitBuilder::beginDeclarationConstruction(const ExprAST& syntax,
                                                       bool imported) {
  using namespace program;
  const auto* expression = &syntax;
  if (const auto* moon = dynamic_cast<const ast::MoonScopeAST*>(expression);
      moon && !moon->isOwnBundle()) {
    return;
  }
  if (expression->getType() == ast::ASTNodeType::USING ||
      expression->getType() == ast::ASTNodeType::MANIFEST) {
    return;
  }
  if (expression->getType() == ast::ASTNodeType::DECLARE_TYPE) {
    return;
  }
  if (const auto* moon = dynamic_cast<const ast::MoonScopeAST*>(expression)) {
    const auto localId =
        sourceContext().declarationRegistry().getDeclarationId(*(moon));
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(localId);
    this->reserveSemanticDeclaration(localId);
    auto& record = selectDeclaration<program::ModuleDeclarationRecord>(
        construction_.modules, localId);
    record.definition =
        moon->isOwnBundle() ? DefinitionKind::Data : DefinitionKind::Imported;
    record.name = identity.name;
    record.owner = identity.owner
                       ? this->reserveSemanticDeclaration(identity.owner)
                       : DeclarationId{};
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.bundleHash = identity.bundleHash;
    record.origins.push_back(this->origin(*moon));
    auto* scope = sourceContext().lookupModuleScope(localId);
    if (!scope) {
      support::logAndThrowError("Missing prepared library scope");
    }
    SemanticContext::ScopeSwitchGuard libraryScope(sourceContext(), scope);
    beginDeclarationsConstruction(moon->getBody(), !moon->isOwnBundle());
    return;
  }
  if (const auto* module = dynamic_cast<const ast::ModuleAST*>(expression)) {
    const auto localId =
        sourceContext().declarationRegistry().getDeclarationId(*(module));
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(localId);
    this->reserveSemanticDeclaration(localId);
    auto& record = selectDeclaration<program::ModuleDeclarationRecord>(
        construction_.modules, localId);
    record.definition =
        imported ? DefinitionKind::Imported : DefinitionKind::Data;
    record.name = identity.name;
    record.owner = identity.owner
                       ? this->reserveSemanticDeclaration(identity.owner)
                       : DeclarationId{};
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.bundleHash = identity.bundleHash;
    record.origins.push_back(this->origin(*module));
    auto* scope = sourceContext().lookupModuleScope(localId);
    if (!scope) {
      support::logAndThrowError("Missing collected module scope");
    }
    SemanticContext::ScopeSwitchGuard moduleScope(sourceContext(), scope);
    beginDeclarationsConstruction(module->getBody(), imported);
    return;
  }
  if (const auto* definition =
          dynamic_cast<const ast::ClassDefinitionAST*>(expression)) {
    if (definition->isPartial()) {
      return;
    }
    if (definition->isGeneric()) {
      const auto local =
          sourceContext().declarationRegistry().getDeclarationId(*(definition));
      const auto& identity =
          sourceContext().declarationRegistry().getDeclarationRecord(local);
      this->reserveSemanticDeclaration(local);
      auto& record = selectDeclaration<program::ClassDeclarationRecord>(
          construction_.classTemplates, local);
      record.name = definition->getName();
      record.definition = DefinitionKind::Template;
      record.owner = identity.owner
                         ? this->reserveSemanticDeclaration(identity.owner)
                         : DeclarationId{};
      record.module = identity.module
                          ? this->reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
      record.bundleHash = identity.bundleHash;
      record.origins = {this->origin(*definition)};
      this->classLifetimes(*definition, record,
                           this->reserveSemanticDeclaration(local));
      record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                          .serialize(*definition)
                                          .SerializeAsString(),
                                      {}};
      for (const auto& method : definition->getMethods()) {
        if (sourceContext().state().prototypes.isTemplate(
                method.function->getProto())) {
          beginFunctionDeclarationConstruction(*method.function, {});
        }
      }
      if (!imported) {
        for (const auto& [instance, syntax] :
             sourceContext().state().classes.instances(
                 sourceContext().declarationRegistry().getDeclarationId(
                     *(definition)))) {
          if (syntax->isPrecompiled()) {
            constructClassDefinition(
                sourceContext().types()->getClass(instance), syntax.get());
          }
        }
      }
      return;
    }
    const auto selected = sourceContext().lookupClass(definition->getName());
    this->type(selected);
    constructClassDefinition(selected, definition);
    for (const auto& method : definition->getMethods()) {
      const auto& proto = method.function->getProto();
      if (sourceContext().state().prototypes.isTemplate(proto)) {
        beginFunctionDeclarationConstruction(*method.function, {});
        continue;
      }
      const auto* member = selected->getMethodForArgs(
          proto.getName(), sourceContext()
                               .state()
                               .prototypes.get(proto)
                               .getResolvedParamTypes());
      if (!member) {
        support::logAndThrowError("Missing resolved class method signature",
                                  method.function->getLocation());
      }
      FunctionInfo signature{member->returnType, member->paramTypes, {}};
      signature.declarationId = member->declarationId;
      signature.canThrow = member->canThrow;
      signature.qualifiedName = sourceContext().expressionFacts().name(proto);
      beginFunctionDeclarationConstruction(*method.function, signature);
    }
    return;
  }
  if (const auto* definition =
          dynamic_cast<const ast::InterfaceDefinitionAST*>(expression)) {
    if (definition->isGeneric()) {
      const auto local =
          sourceContext().declarationRegistry().getDeclarationId(*(definition));
      const auto& identity =
          sourceContext().declarationRegistry().getDeclarationRecord(local);
      auto& record = selectDeclaration<program::InterfaceDeclarationRecord>(
          construction_.interfaceTemplates, local);
      record.name = definition->getName();
      record.definition = DefinitionKind::Template;
      record.owner = identity.owner
                         ? this->reserveSemanticDeclaration(identity.owner)
                         : DeclarationId{};
      record.module = identity.module
                          ? this->reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
      record.bundleHash = identity.bundleHash;
      record.origins = {this->origin(*definition)};
      this->classLifetimes(*definition, record,
                           this->reserveSemanticDeclaration(local));
      record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                          .serialize(*definition)
                                          .SerializeAsString(),
                                      {}};
    } else {
      constructInterfaceDefinition(
          sourceContext().types()->getInterface(
              sourceContext().declarationRegistry().getDeclarationId(
                  *(definition))),
          *definition);
    }
    return;
  }
  if (const auto* enumeration =
          dynamic_cast<const ast::EnumDefinitionAST*>(expression)) {
    if (enumeration->isGeneric()) {
      const auto local = sourceContext().declarationRegistry().getDeclarationId(
          *(enumeration));
      const auto& identity =
          sourceContext().declarationRegistry().getDeclarationRecord(local);
      this->reserveSemanticDeclaration(local);
      auto& record = selectDeclaration<program::EnumDeclarationRecord>(
          construction_.enumTemplates, local);
      record.name = enumeration->getName();
      record.definition = DefinitionKind::Template;
      record.owner = identity.owner
                         ? this->reserveSemanticDeclaration(identity.owner)
                         : DeclarationId{};
      record.module = identity.module
                          ? this->reserveSemanticDeclaration(identity.module)
                          : DeclarationId{};
      record.bundleHash = identity.bundleHash;
      record.origins = {this->origin(*enumeration)};
      record.underlyingType = this->type(
          sun::types::Types::fromString(enumeration->getUnderlyingTypeName()));
      record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                          .serialize(*enumeration)
                                          .SerializeAsString(),
                                      {}};
    } else {
      this->type(sourceContext().lookupEnum(enumeration->getName()));
    }
    return;
  }
  if (const auto* variable =
          dynamic_cast<const ast::VariableCreationAST*>(expression)) {
    if (variable->isPrecompiled() || variable->isCExtern()) {
      constructVariable(*variable,
                        sourceContext().expressionFacts().get(*(variable)));
    }
    return;
  }
  // Module assertions are analyzed with the source bodies, after
  // declarations.
  if (expression->getType() == ast::ASTNodeType::CALL ||
      expression->getType() == ast::ASTNodeType::GENERIC_CALL) {
    /** Analysis checks imported assertions before declaration construction. */
    return;
  }
  const auto* functionSyntax =
      dynamic_cast<const ast::FunctionAST*>(expression);
  if (!functionSyntax) {
    support::logAndThrowError(
        "Unprepared module statement: " + expression->toString(),
        expression->getLocation());
  }
  const auto& function = *functionSyntax;
  if (function.isExtern() && !function.isCExtern()) {
    return;
  }
  const auto& proto = function.getProto();
  const auto localId =
      sourceContext().declarationRegistry().getDeclarationId(function);
  if (sourceContext().state().prototypes.isTemplate(proto)) {
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(localId);
    this->reserveSemanticDeclaration(localId);
    auto& record = selectDeclaration<program::FunctionDeclarationRecord>(
        construction_.functions, localId);
    record.name = proto.getName();
    record.definition = DefinitionKind::Template;
    record.templateCanThrow = proto.canThrow();
    record.origins = {this->origin(function)};
    record.owner = identity.owner
                       ? this->reserveSemanticDeclaration(identity.owner)
                       : DeclarationId{};
    record.module = identity.module
                        ? this->reserveSemanticDeclaration(identity.module)
                        : DeclarationId{};
    record.bundleHash = identity.bundleHash;
    this->lifetimeParameters(proto, record,
                             this->reserveSemanticDeclaration(localId));
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(function)
                                        .SerializeAsString(),
                                    {}};
    return;
  }
  const auto candidates = sourceContext().getAllFunctions(proto.getName());
  const auto resolved = std::find_if(
      candidates.begin(), candidates.end(), [&](const FunctionInfo& candidate) {
        return candidate.declarationId == localId;
      });
  if (resolved == candidates.end()) {
    support::logAndThrowError("Missing collected function signature");
  }
  beginFunctionDeclarationConstruction(function, *resolved);
}

void SemanticUnitBuilder::beginFunctionDeclarationConstruction(
    const ast::FunctionAST& function, const FunctionInfo& resolved) {
  if (!constructionEnabled() ||
      construction_.functions.contains(
          sourceContext().declarationRegistry().getDeclarationId(function))) {
    return;
  }
  using namespace program;
  const auto& proto = function.getProto();
  const auto localId =
      sourceContext().declarationRegistry().getDeclarationId(function);
  const auto id = this->reserveSemanticDeclaration(localId);
  auto& record = selectDeclaration<program::FunctionDeclarationRecord>(
      construction_.functions, localId);
  record.name = proto.getName();
  record.definition = function.isCExtern()       ? DefinitionKind::Foreign
                      : function.isPrecompiled() ? DefinitionKind::Imported
                                                 : DefinitionKind::Executable;
  record.origins = {this->origin(function)};
  if (sourceContext()
          .declarationRegistry()
          .getSourceDeclaration(localId)
          .specialization) {
    record.origins.front() = this->origin(function.getLocation(), true);
    record.origins.front().instance = id;
  }
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(localId);
  const auto& identitySource =
      sourceContext().declarationRegistry().getSourceDeclaration(localId);
  record.bundleHash = identity.bundleHash;
  const auto* ownerSyntax = identity.owner
                                ? dynamic_cast<const ast::ClassDefinitionAST*>(
                                      sourceContext()
                                          .declarationRegistry()
                                          .getSourceDeclaration(identity.owner)
                                          .astNode)
                                : nullptr;
  if (ownerSyntax && ownerSyntax->isPrecompiled() && !function.isCExtern() &&
      !identitySource.specialization &&
      !sourceContext()
           .declarationRegistry()
           .getSourceDeclaration(identity.owner)
           .specialization) {
    record.definition = DefinitionKind::Imported;
  }
  const auto methodOwner =
      ownerSyntax && ownerSyntax->isPartial() &&
              sourceContext().getCurrentClass()
          ? sourceContext().getCurrentClass()->getDeclarationId()
          : identity.owner;
  record.owner = methodOwner ? this->reserveSemanticDeclaration(methodOwner)
                             : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.externalSymbol =
      function.isCExtern() ? proto.getLinkName()
      : proto.getName() == "main" && !identity.owner
          ? "main"
          : sourceContext().state().declarationRegistry.getLinkerSymbol(
                id, "function");
  if (methodOwner &&
      sourceContext().declarationRegistry().getSourceKind(methodOwner) ==
          semantic_analysis::DeclarationKind::Class) {
    for (const auto& member :
         sourceContext().types()->getClass(methodOwner)->getMethods()) {
      if (member.declarationId == localId) {
        record.isInheritedDefault = bool(member.defaultImplementation);
        break;
      }
    }
  }
  if (sourceContext().state().prototypes.isTemplate(proto)) {
    record.definition = DefinitionKind::Template;
    record.templateCanThrow = proto.canThrow();
    record.generic = TemplateRecord{sun::serialization::ASTSerializer()
                                        .serialize(function)
                                        .SerializeAsString(),
                                    {}};
    this->lifetimeParameters(proto, record, id);
    return;
  }
  if (!resolved.returnType) {
    support::logAndThrowError(
        "Missing resolved function signature for '" + proto.getName() + "'",
        function.getLocation());
  }
  auto ownerClass =
      identity.owner &&
              sourceContext().declarationRegistry().getSourceKind(
                  identity.owner) == semantic_analysis::DeclarationKind::Class
          ? sourceContext().types()->getClass(methodOwner)
          : nullptr;
  if (ownerClass) {
    record.owner =
        this->reserveSemanticDeclaration(ownerClass->getDeclarationId());
  }
  auto ownerInterface =
      identity.owner && sourceContext().declarationRegistry().getSourceKind(
                            identity.owner) ==
                            semantic_analysis::DeclarationKind::Interface
          ? sourceContext().types()->getInterface(identity.owner)
          : nullptr;
  if (ownerInterface) {
    record.definition = DefinitionKind::Contract;
  }
  record.isConstMethod = proto.isConstMethod();
  record.isConstructor =
      identity.owner &&
      sourceContext().declarationRegistry().getSourceKind(identity.owner) ==
          semantic_analysis::DeclarationKind::Class &&
      proto.getName() == "init";
  this->lifetimeParameters(proto, record, id);
  record.lifetimes.results.push_back(
      this->lifetimeContract(resolved.returnType, record));
  TypeRecord signature;
  signature.kind = TypeKind::Function;
  signature.requiresUnsafe = resolved.isCExtern || proto.isUnsafeMethod();
  signature.isCVariadic = proto.isCVariadic();
  signature.canThrow = resolved.canThrow;
  signature.result = this->type(resolved.returnType);
  if (ownerClass || ownerInterface) {
    const auto receiver =
        sourceContext().state().declarationRegistry.registerDeclaration(
            semantic_analysis::DeclarationKind::Parameter, "this", localId,
            identity.module, {}, {}, "receiver", 0);
    construction_.receivers.emplace(localId, receiver);
    TypeRecord reference;
    reference.kind = TypeKind::Reference;
    reference.element =
        this->type(ownerClass ? sun::types::TypePtr(ownerClass)
                              : sun::types::TypePtr(ownerInterface));
    reference.isMutable = !proto.isConstMethod();
    ParameterDeclarationRecord parameter;
    parameter.name = "this";
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type = this->internType(reference);
    parameter.origins = record.origins;
    const auto published = this->reserveSemanticDeclaration(receiver);
    this->defineDeclaration(published, parameter);
    construction_.declarationTypes.emplace(receiver, parameter.type);
    record.parameters.push_back(published);
    record.lifetimes.parameters.push_back({});
    signature.parameters.push_back(parameter.type);
  }
  for (size_t i = 0; i < resolved.paramTypes.size(); ++i) {
    const bool packed = i >= proto.getArgs().size();
    const auto packIndex = i - proto.getArgs().size();
    const auto parameterId = packed ? sourceContext()
                                          .declarationRegistry()
                                          .getDeclarationIdentity(proto)
                                          .variadicParameters.at(packIndex)
                                    : sourceContext()
                                          .declarationRegistry()
                                          .getDeclarationIdentity(proto)
                                          .parameters.at(i);
    ParameterDeclarationRecord parameter;
    parameter.name = packed ? proto.getVariadicParam().elementName(packIndex)
                            : proto.getArgs()[i].first;
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type = this->type(resolved.paramTypes.at(i));
    parameter.lifetimes =
        this->lifetimeContract(resolved.paramTypes.at(i), record);
    if (ownerClass && !packed && !proto.getArgs()[i].second.isLambda() &&
        resolved.paramTypes[i]->isLambda() &&
        static_cast<const sun::types::LambdaType&>(*resolved.paramTypes[i])
            .hasRefCaptures()) {
      parameter.lifetimes.lifetime = {program::LifetimeKind::Receiver, {}};
    }
    record.lifetimes.parameters.push_back(parameter.lifetimes);
    parameter.origins = record.origins;
    const auto parameterOutput = this->reserveSemanticDeclaration(parameterId);
    this->defineDeclaration(parameterOutput, parameter);
    construction_.declarationTypes.emplace(parameterId, parameter.type);
    record.parameters.push_back(parameterOutput);
    signature.parameters.push_back(parameter.type);
  }
  record.type = this->internType(signature);
  if (identitySource.specialization) {
    const auto& selected = *identitySource.specialization;
    Specialization key;
    key.origin = this->reserveSemanticDeclaration(selected.source);
    key.enclosing = selected.enclosing
                        ? this->reserveSemanticDeclaration(selected.enclosing)
                        : DeclarationId{};
    for (const auto& argument : selected.arguments) {
      key.arguments.push_back(this->type(argument));
    }
    if (selected.variadic) {
      key.variadic.emplace();
      for (const auto& argument : *selected.variadic) {
        key.variadic->push_back(this->type(argument));
      }
    }
    record.specialization = key;
  }
}

program::LambdaConstruction SemanticUnitBuilder::beginLambdaConstruction(
    const ast::LambdaAST& lambda, const FunctionInfo& signature,
    sun::types::TypePtr type) {
  if (!constructionEnabled()) {
    return {};
  }
  const auto local =
      sourceContext().declarationRegistry().getDeclarationId(lambda);
  const auto id = this->reserveSemanticDeclaration(local);
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(local);
  auto& record = selectDeclaration<program::LambdaDeclarationRecord>(
      construction_.functions, local);
  record.name = "lambda";
  record.type = this->type(type);
  record.definition = program::DefinitionKind::Executable;
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.origins = {this->origin(lambda)};
  record.externalSymbol =
      sourceContext().state().declarationRegistry.getLinkerSymbol(id, "lambda");
  this->lifetimeParameters(lambda.getProto(), record, id);
  record.lifetimes.results.push_back(
      this->lifetimeContract(signature.returnType, record));
  std::vector<program::ResolvedCapture> captures;
  for (const auto& capture : signature.captures) {
    const auto mode =
        capture.kind == CaptureKind::Owned ? program::CaptureMode::Move
        : capture.kind == CaptureKind::Borrow
            ? (capture.isConst ? program::CaptureMode::Borrow
                               : program::CaptureMode::BorrowMutable)
            : program::CaptureMode::Copy;
    const auto source =
        capture.kind == CaptureKind::Borrow
            ? this->place(capture.declarationId, this->origin(lambda))
            : this->storage(capture.declarationId, this->origin(lambda));
    captures.push_back({this->reserveSemanticDeclaration(capture.declarationId),
                        this->type(capture.type), source, mode,
                        capture.isConst});
  }
  DeclarationId environment;
  if (!captures.empty()) {
    environment = this->reserveSemanticDeclaration(
        sourceContext().state().declarationRegistry.registerDeclaration(
            DeclarationKind::Variable, "lambda.environment", identity.owner,
            identity.module, {}, local, "environment"));
  }
  auto pending =
      this->beginLambdaConstruction(id, record, captures, environment);
  for (size_t i = 0; i < signature.paramTypes.size(); ++i) {
    const auto parameterId = sourceContext()
                                 .declarationRegistry()
                                 .getDeclarationIdentity(lambda.getProto())
                                 .parameters.at(i);
    program::ParameterDeclarationRecord parameter;
    parameter.name = lambda.getProto().getArgs()[i].first;
    parameter.owner = id;
    parameter.module = record.module;
    parameter.type = this->type(signature.paramTypes[i]);
    parameter.origins = record.origins;
    parameter.lifetimes =
        this->lifetimeContract(signature.paramTypes[i], record);
    record.lifetimes.parameters.push_back(parameter.lifetimes);
    const auto published = this->reserveSemanticDeclaration(parameterId);
    this->defineDeclaration(published, parameter);
    construction_.declarationTypes.emplace(parameterId, parameter.type);
    record.parameters.push_back(published);
  }
  construction_.activeFunctions.push_back(local);
  return pending;
}

void SemanticUnitBuilder::finishLambdaConstruction(
    const ast::LambdaAST& lambda, const program::LambdaConstruction& pending) {
  if (!constructionEnabled()) {
    return;
  }
  auto& record =
      mutableDeclaration<LambdaDeclarationRecord>(pending.declaration);
  const auto value = this->finishLambdaConstruction(
      pending, record, this->node(lambda.getBody()));
  construction_.activeFunctions.pop_back();
  construction_.nodes.insert_or_assign(&lambda, value);
}

void SemanticUnitBuilder::constructBoundMethod(
    const ast::MemberAccessAST& member, const sun::types::ClassMethod& method,
    sun::types::TypePtr type) {
  if (!constructionEnabled()) {
    return;
  }
  using namespace program;
  const auto& function = semanticFunction(method.declarationId);
  const auto signature = this->type(function.type);
  const auto receiverType = signature.parameters.at(0);
  const auto source = this->origin(member);
  const auto receiver =
      this->argument(*member.getObject(), receiverType, source);
  const auto storage = this->buildDereference(this->type(receiverType).element,
                                              source, receiver);
  const auto closure = this->buildClosure(
      this->type(type), ValueCategory::Value, source,
      this->reserveSemanticDeclaration(method.declarationId),
      {{function.parameters.at(0), storage,
        method.isConst ? CaptureMode::Borrow : CaptureMode::BorrowMutable}},
      {{}, true});
  construction_.nodes.insert_or_assign(&member, closure);
}

DeclarationId SemanticUnitBuilder::semanticReceiver(
    const ast::FunctionAST& function) const {
  if (!constructionEnabled()) {
    return {};
  }
  const auto found = construction_.receivers.find(
      sourceContext().declarationRegistry().getDeclarationId(function));
  return found == construction_.receivers.end() ? DeclarationId{}
                                                : found->second;
}

void SemanticUnitBuilder::beginFunctionConstruction(
    const ast::FunctionAST& function) {
  if (constructionEnabled() && !function.isPrecompiled() &&
      !function.isExtern()) {
    const auto found = construction_.functions.find(
        sourceContext().declarationRegistry().getDeclarationId(function));
    if (found != construction_.functions.end() &&
        mutableDeclaration<FunctionDeclarationRecord>(*found).definition ==
            program::DefinitionKind::Imported) {
      return;
    }
    construction_.activeFunctions.push_back(
        sourceContext().declarationRegistry().getDeclarationId(function));
    construction_.currentInstance =
        sourceContext()
                .state()
                .declarationRegistry
                .getSourceDeclaration(
                    sourceContext().declarationRegistry().getDeclarationId(
                        function))
                .specialization
            ? reserveSemanticDeclaration(
                  sourceContext().declarationRegistry().getDeclarationId(
                      function))
            : DeclarationId{};
  }
}

void SemanticUnitBuilder::constructInterfaceDefinition(
    sun::types::TypePtr type, const ast::InterfaceDefinitionAST& definition) {
  if (!constructionEnabled() || type_analysis::mentionsTypeParameter(type)) {
    return;
  }
  using namespace program;
  const auto& selected = static_cast<const sun::types::InterfaceType&>(*type);
  const auto local = selected.getDeclarationId();
  if (!construction_.completedInterfaces.insert(local).second) {
    return;
  }
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(local);
  const auto& identitySource =
      sourceContext().declarationRegistry().getSourceDeclaration(local);
  const auto owner = this->reserveSemanticDeclaration(local);
  InterfaceDeclarationRecord record;
  record.name = definition.getName();
  record.type = this->type(type);
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.bundleHash = identity.bundleHash;
  record.origins = {this->origin(definition)};
  if (identitySource.specialization) {
    const auto& instance = *identitySource.specialization;
    Specialization key;
    key.origin = this->reserveSemanticDeclaration(instance.source);
    key.enclosing = instance.enclosing
                        ? this->reserveSemanticDeclaration(instance.enclosing)
                        : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(this->type(argument));
    }
    record.specialization = key;
    record.origins.front().instance = owner;
    for (size_t index = 0; index < definition.getLifetimeParameters().size();
         ++index) {
      const auto& name = definition.getLifetimeParameters()[index].name;
      const auto generated =
          sourceContext().state().declarationRegistry.registerDeclaration(
              semantic_analysis::DeclarationKind::LifetimeParameter, name,
              local, identity.module, {},
              sourceContext()
                  .declarationRegistry()
                  .getDeclarationIdentity(definition)
                  .lifetimeParameters.at(index));
      LifetimeParameterDeclarationRecord parameter;
      parameter.name = name;
      parameter.owner = owner;
      parameter.module = record.module;
      parameter.origins = record.origins;
      const auto id = this->reserveSemanticDeclaration(generated);
      this->defineDeclaration(id, parameter);
      record.lifetimeParameters.push_back(id);
    }
    construction_.classLifetimeScopes.emplace(owner.index(),
                                              record.lifetimeParameters);
  } else {
    this->classLifetimes(definition, record, owner);
  }
  for (const auto& field : selected.getFields()) {
    record.fields.push_back(
        this->reserveSemanticDeclaration(field.declarationId));
    if (sourceContext()
            .declarationRegistry()
            .getDeclarationRecord(field.declarationId)
            .owner != local) {
      continue;
    }
    FieldDeclarationRecord requirement;
    requirement.name = field.name;
    requirement.type = this->type(field.type);
    requirement.owner = owner;
    requirement.module = record.module;
    requirement.origins = record.origins;
    requirement.lifetimes = this->lifetimeContract(field.type, record);
    this->defineDeclaration(
        this->reserveSemanticDeclaration(field.declarationId), requirement);
  }
  this->defineDeclaration(owner, record);
  for (const auto& member : selected.getMethods()) {
    if (sourceContext()
            .declarationRegistry()
            .getDeclarationRecord(member.declarationId)
            .owner != local) {
      continue;
    }
    const auto* function = dynamic_cast<const ast::FunctionAST*>(
        sourceContext()
            .declarationRegistry()
            .getSourceDeclaration(member.declarationId)
            .astNode);
    if (!function) {
      support::logAndThrowError(
          "Interface method has no prepared source signature",
          definition.getLocation());
    }
    FunctionInfo signature{member.returnType, member.paramTypes, {}};
    signature.declarationId = member.declarationId;
    signature.canThrow = member.canThrow;
    beginFunctionDeclarationConstruction(*function, signature);
  }
}

void SemanticUnitBuilder::constructClassDefinition(
    sun::types::TypePtr type, const ast::ClassDefinitionAST* definition) {
  if (!constructionEnabled()) {
    return;
  }
  const auto& selected = static_cast<const sun::types::ClassType&>(*type);
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(
          selected.getDeclarationId());
  const auto& identitySource =
      sourceContext().declarationRegistry().getSourceDeclaration(
          selected.getDeclarationId());
  const auto local = selected.getDeclarationId();
  const bool entered = construction_.completingImports.insert(local).second;
  auto restoreCompletion = llvm::make_scope_exit([&] {
    if (entered) {
      construction_.completingImports.erase(local);
    }
  });
  /** Publish signatures of concrete instances prepared during abstract checks.
   */
  auto prepareImportedMethods = [&] {
    if (!definition) {
      return;
    }
    for (const auto& method : definition->getMethods()) {
      const auto& proto = method.function->getProto();
      FunctionInfo signature{
          sourceContext().state().prototypes.get(proto).getResolvedReturnType(),
          sourceContext().state().prototypes.get(proto).getResolvedParamTypes(),
          {}};
      signature.declarationId =
          sourceContext().declarationRegistry().getDeclarationId(
              *(method.function));
      signature.canThrow = proto.canThrow();
      beginFunctionDeclarationConstruction(*method.function, signature);
      if (definition->isPrecompiled() &&
          !sourceContext().state().prototypes.isTemplate(proto)) {
        semanticFunction(sourceContext().declarationRegistry().getDeclarationId(
                             *(method.function)))
            .definition = program::DefinitionKind::Imported;
      }
    }
  };
  if (auto found =
          construction_.classDefinitions.find(selected.getDeclarationId());
      found != construction_.classDefinitions.end()) {
    prepareImportedMethods();
    return;
  }
  auto& record = mutableDeclaration<ClassDeclarationRecord>(local);
  record.type = this->type(type);
  record.isException = selected.isException();
  if (record.isException) {
    for (const auto& field : selected.getFields()) {
      record.exceptionFieldSignature +=
          ":" + field.name + ":" + field.type->toString();
    }
  }
  if (selected.getExceptionParent()) {
    record.exceptionParent = this->type(selected.getExceptionParent());
  }
  record.destructor =
      selected.deinitializer
          ? this->reserveSemanticDeclaration(selected.deinitializer)
          : DeclarationId{};
  record.name = identity.name;
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  const auto* syntax = identitySource.astNode;
  if (identitySource.specialization) {
    const auto& instance = *identitySource.specialization;
    syntax = sourceContext()
                 .declarationRegistry()
                 .getSourceDeclaration(instance.source)
                 .astNode;
    program::Specialization key;
    key.origin = this->reserveSemanticDeclaration(instance.source);
    key.enclosing = instance.enclosing
                        ? this->reserveSemanticDeclaration(instance.enclosing)
                        : DeclarationId{};
    for (const auto& argument : instance.arguments) {
      key.arguments.push_back(this->type(argument));
    }
    record.specialization = key;
  }
  record.origins = {this->origin(*syntax)};
  record.bundleHash = identity.bundleHash;
  const auto owner =
      this->reserveSemanticDeclaration(selected.getDeclarationId());
  if (identitySource.specialization) {
    record.origins.front().instance = owner;
  }
  const auto* classSyntax =
      definition ? definition
                 : dynamic_cast<const ast::ClassDefinitionAST*>(syntax);
  if (classSyntax) {
    this->classLifetimes(*classSyntax, record, owner);
  }
  for (const auto& field : selected.getFields()) {
    record.fields.push_back(
        this->reserveSemanticDeclaration(field.declarationId));
  }
  construction_.classDefinitions.insert(local);
  for (const auto& field : selected.getFields()) {
    program::FieldDeclarationRecord member;
    member.name = field.name;
    member.type = this->type(field.type);
    member.owner = owner;
    member.module = record.module;
    member.origins = record.origins;
    member.lifetimes = this->lifetimeContract(field.type, record);
    this->defineDeclaration(
        this->reserveSemanticDeclaration(field.declarationId), member);
  }
  prepareImportedMethods();
}

void SemanticUnitBuilder::constructTypeDeclaration(
    const ast::DeclareTypeAST& declaration, sun::types::TypePtr type) {
  if (!constructionEnabled()) {
    return;
  }
  const auto selected = this->type(type);
  if (!declaration.hasAlias()) {
    return;
  }
  const auto local =
      sourceContext().declarationRegistry().getDeclarationId(declaration);
  const auto id = this->reserveSemanticDeclaration(local);
  if (this->state(id) == program::RecordState::Complete) {
    return;
  }
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(local);
  program::AliasDeclarationRecord record;
  record.name = declaration.getAliasName();
  record.type = selected;
  record.owner = identity.owner
                     ? this->reserveSemanticDeclaration(identity.owner)
                     : DeclarationId{};
  record.module = identity.module
                      ? this->reserveSemanticDeclaration(identity.module)
                      : DeclarationId{};
  record.bundleHash = identity.bundleHash;
  record.origins = {this->origin(declaration)};
  this->defineDeclaration(id, record);
}

void SemanticUnitBuilder::constructEnumDefinition(sun::types::TypePtr type) {
  if (constructionEnabled()) {
    completeEnum(type);
  }
}

void SemanticUnitBuilder::finishFunctionConstruction(
    const ast::FunctionAST& function) {
  if (!constructionEnabled() || function.isPrecompiled() ||
      (function.isExtern() && !function.isCExtern())) {
    return;
  }
  using namespace program;
  const auto unit = this->type(sun::types::Types::Void());

  if (!construction_.activeFunctions.empty() &&
      construction_.activeFunctions.back() ==
          sourceContext().declarationRegistry().getDeclarationId(function)) {
    construction_.activeFunctions.pop_back();
  }
  auto& record = semanticFunction(
      sourceContext().declarationRegistry().getDeclarationId(function));
  if (record.definition == DefinitionKind::Template ||
      record.definition == DefinitionKind::Imported) {
    return;
  }
  construction_.currentInstance = {};
  if (record.definition == DefinitionKind::Foreign) {
    this->defineDeclaration(
        this->reserveSemanticDeclaration(
            sourceContext().declarationRegistry().getDeclarationId(function)),
        record);
    return;
  }
  std::vector<SemanticNodeId> operations;
  for (const auto& statement : function.getBody().getBody()) {
    operations.push_back(this->node(*statement));
  }
  SemanticNodeId body;
  if (auto existing = construction_.nodes.find(&function.getBody());
      existing != construction_.nodes.end()) {
    body = existing->second;
  } else {
    body = this->buildBlock(unit, ValueCategory::Statement,
                            this->origin(function.getBody()), operations);
  }
  this->finishFunctionConstruction(
      this->reserveSemanticDeclaration(
          sourceContext().declarationRegistry().getDeclarationId(function)),
      record, body);
}

}  // namespace sun::semantic_analysis::program
