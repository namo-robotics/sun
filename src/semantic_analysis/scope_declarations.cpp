// Declaration registration and validation within a semantic scope.

#include <cassert>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "ast/class_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/module_ast.h"
#include "ast/prototype_ast.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/visibility.h"
#include "support/error.h"
#include "support/position.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/type.h"
#include "types/type_utils.h"

using sun::semantic_analysis::QualifiedName;
using sun::types::TypePtr;

using sun::support::logAndThrowError;
using sun::support::Position;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/**
 * Returns the scope of a conflicting global or module variable, or null when
 * the declaration does not shadow one. Lookup stays within the current bundle.
 */
static const SemanticScopeBase* shadowsGlobalVariable(
    const SemanticScopeBase& scope, const std::string& name,
    DeclarationId declarationId) {
  const auto* context = scope.accessCtx();
  const auto* declarations =
      context ? &context->declarationRegistry() : nullptr;
  // Include globals whose initializers have not been analyzed yet, while
  // allowing a global to register its own declaration.
  for (auto* current = &scope; current; current = current->lookupParent()) {
    if (current->getType() != ScopeType::Global &&
        current->getType() != ScopeType::Module) {
      continue;
    }
    const auto global =
        declarations
            ? declarations->findGlobal(QualifiedName(current->scopePath, name))
            : DeclarationId{};
    if (current->variables.contains(name) ||
        (global && global != declarationId)) {
      return current;
    }
  }
  return nullptr;
}

void SemanticScopeBase::declareVariable(
    const std::string& name, TypePtr type, bool isParam, bool isConst,
    sun::semantic_analysis::DeclarationId declarationId) {
  // Block user-defined identifiers starting with underscore
  if (sun::semantic_analysis::isReservedIdentifier(name)) {
    logAndThrowError(
        "Identifier '" + name +
        "' is invalid: names starting with '_' are reserved for builtins");
  }
  const auto* context = accessCtx();
  const auto* declarations =
      context ? &context->declarationRegistry() : nullptr;
  std::optional<Position> location;
  for (auto id = declarationId; declarations && id && !location;) {
    const auto& record = declarations->getDeclarationRecord(id);
    if (record.astNode) {
      location = record.astNode->getLocation();
    }
    id = record.owner;
  }
  if (const auto* shadowedScope =
          shadowsGlobalVariable(*this, name, declarationId)) {
    logAndThrowError(
        "Cannot shadow " +
            std::string(shadowedScope->getType() == ScopeType::Global
                            ? "global"
                            : "module") +
            " variable '" + name + "'",
        location);
  }
  VariableInfo info{type, isAtModuleLevel(), isParam, false};
  info.declarationId = declarationId;
  info.isConst = isConst;
  variables[name] = info;
}

ModuleScope& SemanticScopeBase::declareModule(const std::string& name) {
  auto& child = childModules[name];
  if (!child) {
    auto module = std::make_shared<ModuleScope>();
    module->scopeName = name;
    module->parent = this;
    module->scopePath = scopePath;
    module->scopePath.push_back(name);
    module->qualifiedName = QualifiedName(scopePath, name);
    child = module;
  }
  auto* root = this;
  while (root->parent) {
    root = root->parent;
  }
  root->canonicalModules[QualifiedName(child->scopePath, "")
                             .scopePathString()] = child.get();
  return static_cast<ModuleScope&>(*child);
}

ModuleScope& SemanticScopeBase::declareModule(
    const sun::ast::ModuleAST& declaration, const QualifiedName& name,
    DeclarationId declarationId) {
  auto& module = declareModule(declaration.getName());
  module.declarationId = declarationId;
  if (module.visibilityDeclared &&
      module.visibility != declaration.getVisibility()) {
    sun::support::logSemanticError(
        "module '" + declaration.getName() + "' was previously declared " +
            sun::semantic_analysis::visibilityKeyword(module.visibility) +
            "; all declarations of a module must agree on its visibility",
        declaration.getLocation());
  }
  if (!name.empty()) {
    module.qualifiedName = name;
    module.scopePath = module.qualifiedName.scopePath;
    module.scopePath.push_back(module.qualifiedName.baseName);
  }
  auto* root = this;
  while (root->parent) {
    root = root->parent;
  }
  root->canonicalModules[QualifiedName(module.scopePath, "")
                             .scopePathString()] = &module;
  module.visibility = declaration.getVisibility();
  module.visibilityDeclared = true;
  return module;
}

void SemanticScopeBase::declareClassDefinition(
    const std::string& name, sun::ast::ClassDefinitionAST& definition) {
  classDefinitions[name] = &definition;
}

void SemanticScopeBase::declareTypeAlias(const std::string& name, TypePtr type,
                                         std::optional<Position> loc) {
  if (typeAliases.contains(name)) {
    logAndThrowError(
        "Type alias '" + name + "' is already defined in this scope", loc);
  }
  if (type) {
    typeAliases[name] = std::move(type);
  }
}

void SemanticScopeBase::declareFunction(const std::string& name,
                                        const FunctionInfo& info,
                                        std::optional<Position> loc) {
  // Functions are registered in their enclosing scope. For nested functions,
  // this is the parent function's scope - the scope hierarchy naturally
  // disambiguates between different generic instantiations.
  sun::semantic_analysis::CallableSignature sig{name, info.paramTypes};
  auto existing = functions.find(sig);
  if (existing != functions.end() && info.isForwardDeclaration &&
      !existing->second.isForwardDeclaration) {
    return;
  }
  if (existing != functions.end() && info.declarationId &&
      existing->second.declarationId &&
      existing->second.declarationId != info.declarationId &&
      !info.isForwardDeclaration && !existing->second.isForwardDeclaration &&
      !(info.isCExtern && existing->second.isCExtern)) {
    logAndThrowError("Function '" + name + "' is already defined in this scope",
                     loc);
  }
  // Body checking replaces the collected signature with complete information.
  functions[sig] = info;
}

void SemanticScopeBase::declareGenericIntrinsic(
    const sun::ast::PrototypeAST& proto) {
  GenericFunctionInfo info;
  info.intrinsicPrototype = &proto;
  info.typeParameters = proto.getTypeParameters();
  if (proto.hasReturnType()) {
    info.returnType = *proto.getReturnType();
  }
  info.params = proto.getArgs();
  info.qualifiedName = QualifiedName({}, proto.getName());
  info.definitionScope = shared_from_this();
  genericFunctions.emplace(proto.getName(), std::move(info));
}

void SemanticScopeBase::declareGenericFunction(sun::ast::FunctionAST& func,
                                               const QualifiedName& qname,
                                               DeclarationId declarationId) {
  const sun::ast::PrototypeAST& proto = func.getProto();
  assert(!qname.empty() && "Generic declaration must be named first");
  auto existing = genericFunctions.find(proto.getName());
  // Repeated declaration collection may visit the same template again.
  // A different declaration must not silently replace it.
  if (existing != genericFunctions.end() && existing->second.AST != &func) {
    logAndThrowError("Generic function '" + proto.getName() +
                         "' is already declared in this scope; generic "
                         "function overloads are not supported",
                     func.getLocation());
  }

  GenericFunctionInfo genInfo;
  genInfo.declarationId = declarationId;
  genInfo.AST = &func;
  genInfo.typeParameters = proto.getTypeParameters();
  if (proto.hasReturnType()) {
    genInfo.returnType = *proto.getReturnType();
  }
  genInfo.params = proto.getArgs();
  genInfo.qualifiedName = qname;
  genInfo.definitionScope = shared_from_this();
  genericFunctions[proto.getName()] = genInfo;
}

void SemanticScopeBase::declareModuleVariable(
    const QualifiedName& qualifiedName, TypePtr type,
    sun::semantic_analysis::Visibility visibility, bool isConst, bool isCExtern,
    sun::semantic_analysis::DeclarationId declarationId) {
  VariableInfo info{type, true, false};
  info.declarationId = declarationId;
  info.visibility = visibility;
  info.isConst = isConst;
  info.isCExtern = isCExtern;
  info.qualifiedName = qualifiedName;
  const std::string& baseName = qualifiedName.baseName;
  namespacedVariables[baseName] = info;
  // The plain-name entry created by declareVariable during body analysis
  if (auto it = variables.find(baseName); it != variables.end()) {
    it->second.visibility = visibility;
    it->second.isConst = isConst;
    it->second.isCExtern = isCExtern;
    if (it->second.qualifiedName.empty()) {
      it->second.qualifiedName = info.qualifiedName;
    }
  }
}

void SemanticScopeBase::declareClass(
    const std::string& name, std::shared_ptr<sun::types::ClassType> classType,
    std::optional<Position> loc) {
  // Skip if already registered (diamond import re-registration)
  if (classes.contains(name)) {
    return;
  }
  // Register in current scope
  classes[name] = classType;
}

void SemanticScopeBase::declareGenericClass(const std::string& name,
                                            const GenericClassInfo& info,
                                            std::optional<Position> loc) {
  // Skip if already registered (diamond import re-registration)
  if (genericClasses.contains(name)) {
    return;
  }
  // Register in current scope
  auto& slot = genericClasses[name];
  slot = info;
  slot.definitionScope = shared_from_this();
}

void SemanticScopeBase::declareInterface(
    const std::string& name,
    std::shared_ptr<sun::types::InterfaceType> interfaceType,
    std::optional<Position> loc) {
  // Skip if already registered (diamond import re-registration)
  if (interfaces.contains(name)) {
    return;
  }
  // Register in current scope
  interfaces[name] = interfaceType;
}

void SemanticScopeBase::declareGenericInterface(
    const std::string& name, const GenericInterfaceInfo& info,
    std::optional<Position> loc) {
  // Skip if already registered (diamond import re-registration)
  if (genericInterfaces.contains(name)) {
    return;
  }
  // Register in current scope
  auto& slot = genericInterfaces[name];
  slot = info;
  slot.definitionScope = shared_from_this();
}

void SemanticScopeBase::declareEnum(
    const std::string& name, std::shared_ptr<sun::types::EnumType> enumType) {
  // Register in current scope
  enums[name] = enumType;
}

void SemanticScopeBase::declareGenericEnum(const std::string& name,
                                           GenericEnumInfo info) {
  info.definitionScope = shared_from_this();
  genericEnums[name] = std::move(info);
}

void SemanticScopeBase::declareTypeParameters(
    const std::vector<std::string>& params, const std::vector<TypePtr>& args) {
  auto& scope = *this;
  for (size_t i = 0; i < params.size() && i < args.size(); ++i) {
    // Lifetime names are relative to the signature that wrote the type
    // argument; the specialization the binding builds is shared by every
    // caller, so the names must not leak into it
    scope.typeParameters[params[i]] = sun::types::eraseLifetimeNames(args[i]);
  }
}

}  // namespace sun::semantic_analysis
