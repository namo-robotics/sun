/** @file Registers declarations and resolves names through lexical and imported
 * scopes. */
#include "semantic_analysis/lexical_scope.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ast/class_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/analysis_state.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declaration_rules.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/globals.h"
#include "semantic_analysis/module_path.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/symbol_names.h"
#include "semantic_analysis/type_registry.h"
#include "semantic_analysis/visibility.h"
#include "support/error.h"
#include "support/source_location.h"
#include "types/argument_compatibility.h"
#include "types/class_type.h"
#include "types/enum_type.h"
#include "types/interface_type.h"
#include "types/type.h"
#include "types/type_utils.h"

/** Registers declarations and resolves names through lexical and imported
 * scopes. */
namespace sun::semantic_analysis {
using sun::semantic_analysis::CallableSignature;
using sun::semantic_analysis::QualifiedName;
using sun::support::logAndThrowError;
using sun::support::SourceLocation;
using sun::types::ClassType;
using sun::types::EnumType;
using sun::types::InterfaceType;
using sun::types::TypePtr;

LexicalScope::LexicalScope(DeclarationRegistry& declarations,
                           const TypeRegistry& types)
    : typeParameters(bindings.typeParameters),
      lifetimeParameters(bindings.lifetimeParameters),
      declarations_(declarations),
      types_(types) {}

std::vector<std::shared_ptr<LexicalScope>> LexicalScope::getChildrenSnapshot()
    const {
  std::lock_guard lock(childrenMutex_);
  return children_;
}

void LexicalScope::retainChild(std::shared_ptr<LexicalScope> child) {
  if (!child || child.get() == this || child->parent ||
      child->getType() == ScopeType::Module) {
    logAndThrowError("Child retention requires an unattached non-module scope");
  }
  std::lock_guard lock(childrenMutex_);
  children_.push_back(child);
  child->parent = this;
}

void LexicalScope::addUsingStatement(const UsingStatementInfo& statement) {
  for (const auto& existing : usingStatements_) {
    if (existing.namespacePath == statement.namespacePath &&
        existing.target == statement.target) {
      return;
    }
  }
  if (usingBindingsFrozen_) {
    logAndThrowError("Cannot add a using statement after using bindings are frozen");
  }
  usingStatements_.push_back(statement);
}

void LexicalScope::addUsingBinding(const UsingBinding& binding) {
  for (const auto& existing : usingBindings_) {
    if (existing.sourceScope == binding.sourceScope &&
        existing.isWildcard == binding.isWildcard &&
        existing.localName == binding.localName &&
        existing.sourceName == binding.sourceName) {
      return;
    }
  }
  if (usingBindingsFrozen_) {
    logAndThrowError("Cannot add a using binding after using bindings are frozen");
  }
  usingBindings_.push_back(binding);
}

void LexicalScope::freezeUsingBindings() {
  usingBindingsFrozen_ = true;
  for (const auto& [name, module] : childModules_) {
    module->freezeUsingBindings();
  }
  for (const auto& child : getChildrenSnapshot()) {
    child->freezeUsingBindings();
  }
}

ModuleScope::ModuleScope(DeclarationRegistry& declarations,
                         const TypeRegistry& types, DeclarationId module,
                         SourceFileId file)
    : LexicalScope(declarations, types),
      sourceFileId(file),
      declarationId(module),
      declaredVisibility(
          declarations.getModuleFrontendBindings(module).visibility) {}

/**
 * Returns the scope of a conflicting global or module variable, or null when
 * the declaration does not shadow one. Lookup stays within the current bundle.
 */
static const LexicalScope* shadowsGlobalVariable(const LexicalScope& scope,
                                                 const AccessContext& context,
                                                 const std::string& name,
                                                 DeclarationId declarationId) {
  const auto& declarations = context.declarationRegistry();
  // Include globals whose initializers have not been analyzed yet, while
  // allowing a global to register its own declaration.
  for (auto* current = &scope; current; current = current->lookupParent()) {
    if (current->getType() != ScopeType::Global &&
        current->getType() != ScopeType::Module) {
      continue;
    }
    const auto global =
        declarations.findGlobal(QualifiedName(current->scopePath, name));
    if (current->findVariable(name) || (global && global != declarationId)) {
      return current;
    }
  }
  return nullptr;
}

/** Find a declaration's source location, falling back to its nearest owner.
 * For example, a parameter without its own syntax node uses its function's
 * location for diagnostics.
 * @param context Owning analysis context supplying syntax and identity
 * metadata.
 * @param declarationId Local ID to inspect, or an absent local ID.
 * @return The first available source location, or no location if none exists.
 */
static std::optional<SourceLocation> findDeclarationLocation(
    const AccessContext& context, DeclarationId declarationId) {
  auto currentDeclaration = declarationId;
  while (currentDeclaration) {
    const auto* syntax = context.getDeclarationSyntax(currentDeclaration);
    if (syntax) {
      return syntax->getLocation();
    }
    currentDeclaration = context.declarationRegistry()
                             .getDeclarationRecord(currentDeclaration)
                             .owner;
  }
  return std::nullopt;
}

void LexicalScope::registerVariableBinding(const AccessContext& context,
                                           const std::string& name,
                                           VariableInfo info) {
  validateNotReserved(name, "Identifier", {});

  const auto declarationId = info.declarationId;
  const auto declarationLocation =
      findDeclarationLocation(context, declarationId);

  if (const auto* shadowedScope =
          shadowsGlobalVariable(*this, context, name, declarationId)) {
    const std::string scopeKind =
        shadowedScope->getType() == ScopeType::Global ? "global" : "module";
    logAndThrowError("Cannot shadow " + scopeKind + " variable '" + name + "'",
                     declarationLocation);
  }

  if (findVariable(name)) {
    logAndThrowError(
        "Variable '" + name + "' is already declared in this scope",
        declarationLocation);
  }
  if (const auto module = getModuleBindingOwner()) {
    declarations_.registerModuleBinding(*module, name, declarationId);
    declarations_.getModuleFrontendBindings(*module).variables.emplace(
        declarationId, std::move(info));
  } else {
    bindings.variables.emplace(name, std::move(info));
  }
}

void LexicalScope::declareVariable(
    const AccessContext& context, const std::string& name, TypePtr type,
    bool isParam, bool isConst,
    sun::semantic_analysis::DeclarationId declarationId) {
  registerVariableBinding(context, name,
                          VariableInfo{.type = std::move(type),
                                       .isGlobal = isAtModuleLevel(),
                                       .isFunctionParam = isParam,
                                       .isConst = isConst,
                                       .declarationId = declarationId});
}

void LexicalScope::declareImportedVariable(const AccessContext& context,
                                           const std::string& name,
                                           VariableInfo info) {
  if (!info.declarationId) {
    logAndThrowError("Imported variable requires a declaration identity");
  }
  if (const auto* existing = findVariable(name);
      existing && existing->declarationId == info.declarationId) {
    return;
  }
  registerVariableBinding(context, name, std::move(info));
}

LexicalScope* LexicalScope::findFileScope(SourceFileId file) {
  if (getType() == ScopeType::File) {
    return parent->findFileScope(file);
  }
  if (getType() == ScopeType::Module) {
    const auto& module = static_cast<const ModuleScope&>(*this);
    if (module.sourceFileId == file) {
      return this;
    }
    auto* enclosing = parent->findFileScope(file);
    if (!enclosing) {
      return nullptr;
    }
    const auto found = enclosing->childModules_.find(scopeName);
    return found == enclosing->childModules_.end() ? nullptr
                                                   : found->second.get();
  }
  const bool isMemberEnvironment = getType() == ScopeType::Class ||
                                   getType() == ScopeType::Interface ||
                                   getType() == ScopeType::Parameters;
  if (isMemberEnvironment && getSourceFileId() == file) {
    return this;
  }
  const auto found = fileScopes_.find(file);
  return found == fileScopes_.end() ? nullptr : found->second.get();
}

LexicalScope& LexicalScope::getFileScope(SourceFileId file) {
  auto* scope = findFileScope(file);
  if (!scope) {
    logAndThrowError("File environment has not been prepared");
  }
  return *scope;
}

ModuleScope& LexicalScope::getModuleScope(const std::string& name) const {
  const auto found = childModules_.find(name);
  if (found == childModules_.end()) {
    logAndThrowError("Module fragment has not been prepared: " + name);
  }
  return static_cast<ModuleScope&>(*found->second);
}

LexicalScope& LexicalScope::getOrCreateFileScope(SourceFileId file) {
  if (auto* existing = findFileScope(file)) {
    return *existing;
  }
  if (getType() == ScopeType::File) {
    return parent->getOrCreateFileScope(file);
  }
  if (getType() == ScopeType::Module) {
    const auto& module = static_cast<const ModuleScope&>(*this);
    auto& fragment = parent->getOrCreateFileScope(file).declareModule(
        scopeName, module.declarationId);
    fragment.scopePath = scopePath;
    fragment.qualifiedName = module.qualifiedName;
    fragment.isEmbeddedDependency = isEmbeddedDependency;
    return fragment;
  }
  const bool isMemberEnvironment = getType() == ScopeType::Class ||
                                   getType() == ScopeType::Interface ||
                                   getType() == ScopeType::Parameters;
  LexicalScope* lexicalParent = this;
  std::shared_ptr<LexicalScope> retained;
  if (isMemberEnvironment) {
    // Partial members keep their class and parameter bindings, but inherit
    // using bindings from their own file's namespace fragment.
    switch (getType()) {
      case ScopeType::Class: {
        auto fragment = std::make_shared<ClassScope>(declarations_, types_);
        fragment->classBaseName =
            static_cast<const ClassScope&>(*this).classBaseName;
        retained = std::move(fragment);
        break;
      }
      case ScopeType::Interface: {
        auto fragment = std::make_shared<InterfaceScope>(declarations_, types_);
        fragment->interfaceBaseName =
            static_cast<const InterfaceScope&>(*this).interfaceBaseName;
        retained = std::move(fragment);
        break;
      }
      default:
        retained = std::make_shared<ParameterScope>(declarations_, types_);
        break;
    }
    retained->scopeName = scopeName;
    retained->typeParameters = typeParameters;
    retained->lifetimeParameters = lifetimeParameters;
    lexicalParent = &parent->getOrCreateFileScope(file);
  } else {
    retained = std::make_shared<FileScope>(declarations_, types_, file);
    retained->scopeName = "file " + std::to_string(file);
  }
  retained->scopePath = scopePath;
  lexicalParent->retainChild(retained);
  fileScopes_.emplace(file, retained);
  return *retained;
}

SourceFileId LexicalScope::getSourceFileId() const {
  for (auto* scope = this; scope; scope = scope->parent) {
    if (scope->getType() == ScopeType::File) {
      return static_cast<const FileScope*>(scope)->sourceFileId;
    }
    if (scope->getType() == ScopeType::Module) {
      return static_cast<const ModuleScope*>(scope)->sourceFileId;
    }
  }
  return 0;
}

std::map<std::string, std::shared_ptr<LexicalScope>>
LexicalScope::getModuleChildren() const {
  auto result = childModules_;
  auto owner = getModuleBindingOwner();
  if (!owner) {
    return result;
  }
  const auto* root = this;
  while (root->parent) {
    root = root->parent;
  }
  const auto file = getSourceFileId();
  for (const auto& [name, id] : declarations_.getChildModules(*owner)) {
    if (auto* fragment = root->findModuleFragment(id, file)) {
      result.try_emplace(name, fragment->shared_from_this());
    }
  }
  return result;
}

LexicalScope* LexicalScope::findModuleFragment(DeclarationId module,
                                               SourceFileId file) const {
  const auto* root = this;
  while (root->parent) {
    root = root->parent;
  }
  const auto found = root->moduleFragments_.find(module);
  if (found == root->moduleFragments_.end() || found->second.empty()) {
    return nullptr;
  }
  const auto fragment = found->second.find(file);
  return (fragment == found->second.end() ? found->second.begin() : fragment)
      ->second;
}

DeclarationId LexicalScope::getEnclosingModuleId() const {
  for (auto* scope = this; scope; scope = scope->parent) {
    if (scope->getType() == ScopeType::Module) {
      return static_cast<const ModuleScope*>(scope)->declarationId;
    }
  }
  return {};
}

ModuleScope& LexicalScope::declareModule(const std::string& name,
                                         DeclarationId declaration) {
  if (const auto found = childModules_.find(name);
      found != childModules_.end()) {
    return static_cast<ModuleScope&>(*found->second);
  }
  auto* root = this;
  while (root->parent) {
    root = root->parent;
  }
  const auto owner =
      isLibraryScope(name) ? DeclarationId{} : getEnclosingModuleId();
  const auto id =
      declaration ? declaration : declarations_.getOrCreateModule(name, owner);
  if (declarations_.getDeclarationRecord(id).owner == owner) {
    declarations_.registerModuleBinding(owner, name, id);
  } else {
    declarations_.registerModuleAlias(owner, name, id);
  }
  auto module = std::make_shared<ModuleScope>(declarations_, types_, id,
                                              getSourceFileId());
  module->scopeName = name;
  module->parent = this;
  module->scopePath = scopePath;
  module->scopePath.push_back(name);
  module->qualifiedName = QualifiedName(scopePath, name);
  childModules_.emplace(name, module);
  root->namedModuleFragments_[QualifiedName(module->scopePath, "")
                                  .scopePathString()] = module.get();
  root->moduleFragments_[module->declarationId][module->sourceFileId] =
      module.get();
  return *module;
}

ModuleScope& LexicalScope::declareModule(const sun::ast::ModuleAST& declaration,
                                         const QualifiedName& name,
                                         DeclarationId declarationId) {
  auto& module = declareModule(declaration.getName(), declarationId);
  if (module.declarationId != declarationId) {
    logAndThrowError("Module fragment identity does not match its declaration");
  }
  auto& sharedVisibility =
      declarations_.getModuleFrontendBindings(declarationId).visibility;
  if (sharedVisibility && *sharedVisibility != declaration.getVisibility()) {
    sun::support::logSemanticError(
        "module '" + declaration.getName() + "' was previously declared " +
            sun::semantic_analysis::visibilityKeyword(*sharedVisibility) +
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
  root->namedModuleFragments_[QualifiedName(module.scopePath, "")
                                  .scopePathString()] = &module;
  sharedVisibility = declaration.getVisibility();
  return module;
}

void LexicalScope::registerTypeAliasDeclaration(
    const std::string& name, DeclarationId declaration,
    std::optional<SourceLocation> location) {
  if (declarations_.getSourceKind(declaration) != DeclarationKind::Alias) {
    logAndThrowError(
        "Type alias binding requires an alias declaration local ID");
  }
  const auto existing = findTypeAliasDeclaration(name);
  if (existing && existing != declaration) {
    logAndThrowError(
        "Type alias '" + name + "' is already defined in this scope", location);
  }
  if (const auto module = getModuleBindingOwner()) {
    declarations_.registerModuleBinding(*module, name, declaration);
  } else {
    bindings.aliasDeclarations.try_emplace(name, declaration);
  }
}

DeclarationId LexicalScope::findTypeAliasDeclaration(
    const std::string& name) const {
  if (const auto module = getModuleBindingOwner()) {
    for (auto declaration : declarations_.lookupModuleBindings(*module, name)) {
      if (declarations_.getSourceKind(declaration) == DeclarationKind::Alias) {
        return declaration;
      }
    }
    return {};
  }
  const auto found = bindings.aliasDeclarations.find(name);
  return found == bindings.aliasDeclarations.end() ? DeclarationId{}
                                                    : found->second;
}

void LexicalScope::declareFunction(const AccessContext& context,
                                   const std::string& name,
                                   DeclarationId declaration,
                                   std::optional<SourceLocation> loc) {
  const auto info = context.readCallable(declaration);
  const CallableSignature signature{name, info.paramTypes};
  const auto existing = findFunction(context, signature);
  if (existing) {
    const auto previous = context.readCallable(existing);
    if (info.isForwardDeclaration && !previous.isForwardDeclaration) {
      return;
    }
    if (existing != declaration && !info.isForwardDeclaration &&
        !previous.isForwardDeclaration &&
        !(info.isCExtern && previous.isCExtern)) {
      logAndThrowError(
          "Function '" + name + "' is already defined in this scope", loc);
    }
  }
  if (const auto module = getModuleBindingOwner()) {
    declarations_.registerModuleBinding(*module, name, declaration, existing);
  } else {
    bindings.functions.setDeclaration(signature, declaration);
  }
}

std::vector<DeclarationId> LexicalScope::findFunctions(
    const std::string& name) const {
  if (const auto module = getModuleBindingOwner()) {
    auto candidates = declarations_.lookupModuleBindings(*module, name);
    std::erase_if(candidates, [&](DeclarationId declaration) {
      const auto& record = declarations_.getDeclarationRecord(declaration);
      return record.getSourceKind() != DeclarationKind::Function ||
             record.definition == DefinitionKind::Template;
    });
    return candidates;
  }
  const auto* overloads = bindings.functions.getOverloads(name);
  return overloads ? *overloads : std::vector<DeclarationId>{};
}

DeclarationId LexicalScope::findFunction(
    const AccessContext& context, const CallableSignature& signature) const {
  if (!getModuleBindingOwner()) {
    return bindings.functions.findDeclaration(signature);
  }
  for (const auto declaration : findFunctions(signature.name)) {
    if (sun::types::sameTypeArguments(
            context.readCallable(declaration).paramTypes,
            signature.parameters)) {
      return declaration;
    }
  }
  return {};
}

void LexicalScope::declareGenericFunction(
    const std::string& name, DeclarationId declaration,
    std::optional<SourceLocation> location) {
  const auto existing = findGenericFunction(name);
  if (existing && existing != declaration) {
    logAndThrowError("Generic function '" + name +
                         "' is already declared in this scope; generic "
                         "function overloads are not supported",
                     location);
  }
  auto& record = declarations_.getMutableDeclarationRecord(declaration);
  if (record.getSourceKind() != DeclarationKind::Function) {
    logAndThrowError(
        "Generic function binding requires a function declaration");
  }
  if (const auto module = getModuleBindingOwner()) {
    declarations_.registerModuleBinding(*module, name, declaration);
  } else {
    bindings.genericFunctions.try_emplace(name, declaration);
  }
  record.definition = DefinitionKind::Template;
}

DeclarationId LexicalScope::findGenericFunction(const std::string& name) const {
  if (const auto module = getModuleBindingOwner()) {
    for (const auto declaration :
         declarations_.lookupModuleBindings(*module, name)) {
      const auto& record = declarations_.getDeclarationRecord(declaration);
      if (record.getSourceKind() == DeclarationKind::Function &&
          record.definition == DefinitionKind::Template) {
        return declaration;
      }
    }
    return {};
  }
  const auto found = bindings.genericFunctions.find(name);
  return found == bindings.genericFunctions.end() ? DeclarationId{}
                                                  : found->second;
}

void LexicalScope::setModuleVariableMetadata(const QualifiedName& qualifiedName,
                                             Visibility visibility,
                                             bool isCExtern,
                                             DeclarationId declarationId) {
  auto* info = findVariable(qualifiedName.baseName);
  if (!info || info->declarationId != declarationId) {
    logAndThrowError("Module variable metadata requires its prepared binding");
  }
  info->visibility = visibility;
  info->isCExtern = isCExtern;
  info->qualifiedName = qualifiedName;
}

const VariableInfo* LexicalScope::findVariable(const std::string& name) const {
  if (const auto module = getModuleBindingOwner()) {
    const auto& views =
        declarations_.getModuleFrontendBindings(*module).variables;
    for (const auto declaration :
         declarations_.lookupModuleBindings(*module, name)) {
      const auto found = views.find(declaration);
      if (found != views.end()) {
        return &found->second;
      }
    }
    return nullptr;
  }
  const auto found = bindings.variables.find(name);
  return found == bindings.variables.end() ? nullptr : &found->second;
}

VariableInfo* LexicalScope::findVariable(const std::string& name) {
  return const_cast<VariableInfo*>(std::as_const(*this).findVariable(name));
}

std::map<std::string, VariableInfo> LexicalScope::getVariables() const {
  if (const auto module = getModuleBindingOwner()) {
    std::map<std::string, VariableInfo> result;
    for (const auto& [declaration, info] :
         declarations_.getModuleFrontendBindings(*module).variables) {
      result.emplace(declarations_.getDeclarationRecord(declaration).name,
                     info);
    }
    return result;
  }
  return bindings.variables;
}

std::optional<DeclarationId> LexicalScope::getModuleBindingOwner() const {
  if (getType() == ScopeType::Global ||
      (getType() == ScopeType::File && parent &&
       parent->getType() == ScopeType::Global)) {
    return DeclarationId{};
  }
  if (getType() == ScopeType::Module) {
    const auto module = static_cast<const ModuleScope&>(*this).declarationId;
    if (!module) {
      logAndThrowError(
          "Module scope has no declaration local ID for name binding");
    }
    return module;
  }
  return std::nullopt;
}

DeclarationId LexicalScope::findNominalDeclaration(
    const std::string& name) const {
  if (const auto module = getModuleBindingOwner()) {
    for (auto declaration : declarations_.lookupModuleBindings(*module, name)) {
      const auto kind = declarations_.getSourceKind(declaration);
      if (kind == DeclarationKind::Class ||
          kind == DeclarationKind::Interface || kind == DeclarationKind::Enum) {
        return declaration;
      }
    }
    return {};
  }
  const auto found = bindings.nominalDeclarations.find(name);
  return found == bindings.nominalDeclarations.end() ? DeclarationId{}
                                                      : found->second;
}

void LexicalScope::registerTypeDeclaration(
    const std::string& name, DeclarationId declaration, const std::string& kind,
    std::optional<SourceLocation> location) {
  const auto existing = findNominalDeclaration(name);
  if (existing && existing != declaration) {
    logAndThrowError("Redefinition of " + kind + " '" + name + "'", location);
  }
  if (const auto module = getModuleBindingOwner()) {
    declarations_.registerModuleBinding(*module, name, declaration);
  } else {
    bindings.nominalDeclarations.try_emplace(name, declaration);
  }
}

void LexicalScope::declareTypeParameters(const std::vector<std::string>& params,
                                         const std::vector<TypePtr>& args) {
  auto& scope = *this;
  for (size_t i = 0; i < params.size() && i < args.size(); ++i) {
    // Lifetime names are relative to the signature that wrote the type
    // argument; the specialization the binding builds is shared by every
    // caller, so the names must not leak into it
    scope.typeParameters[params[i]] = sun::types::eraseLifetimeNames(args[i]);
  }
}

using sun::semantic_analysis::isIntrinsic;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * A module-qualified name split at its last dot: "std.io.File" names the
 * symbol "File" in module "std.io". Falsy when the name carries no module.
 * Purely syntactic — finding the module is the caller's step, since callers
 * differ on what an unknown module should mean.
 */
struct DottedName {
  std::string modulePath;
  std::string symbol;

  /** Reports whether this lookup result refers to a declaration. */
  explicit operator bool() const { return !modulePath.empty(); }
};

/** Splits a qualified module name into its component names. */
DottedName splitDotted(const std::string& name) {
  size_t lastDot = name.rfind('.');
  if (lastDot == std::string::npos) {
    return {};
  }
  return {name.substr(0, lastDot), name.substr(lastDot + 1)};
}

/** Search lexical scopes, imported library scopes, and using bindings.
 * For example, a using binding named Local probes its source declaration's
 * name. The probe decides whether a binding is accessible and ready for its
 * caller.
 * @param start First scope to inspect; constness is preserved for the probe.
 * @param name Source name requested by the caller.
 * @param probe Function receiving each candidate scope and its local name.
 * @return The first accepted binding, or an empty result.
 */
template <typename Result, typename Scope, typename Probe>
Result findInScopeChain(Scope* start, const std::string& name, Probe probe) {
  for (auto* scope = start; scope; scope = scope->parent) {
    if (auto result = probe(scope, name)) {
      return result;
    }
    for (const auto& [childName, child] : scope->getModuleChildren()) {
      if (!child || child->getType() != ScopeType::Import) {
        continue;
      }
      if (auto result = probe(child.get(), name)) {
        return result;
      }
      for (const auto& [moduleName, module] : child->getModuleChildren()) {
        if (module && module->getType() == ScopeType::Module) {
          if (auto result = probe(module.get(), name)) {
            return result;
          }
        }
      }
    }
    for (const auto& binding : scope->getUsingBindings()) {
      if (binding.sourceScope &&
          (binding.isWildcard || binding.localName == name)) {
        if (auto result =
                probe(binding.sourceScope,
                      binding.isWildcard ? name : binding.sourceName)) {
          return result;
        }
      }
    }
  }
  return Result{};
}

/** Find an accessible type using the common scope traversal.
 * For example, a class lookup filters private candidates before returning.
 * @param start First lexical scope to inspect.
 * @param context Analysis services for contract reads and diagnostics.
 * @param name Source type name.
 * @param finder Function reading one scope's binding for a supplied name.
 * @return The first accessible binding, or an empty result; denied access
 * throws.
 */
template <typename Result, typename Finder>
Result lookupVisibleInScopeChain(const LexicalScope* start,
                                 const AccessContext& context,
                                 const std::string& name, Finder finder) {
  AccessFilter filter(context, *start);
  /** Apply access checks to one candidate without resolving its type. */
  auto probe = [&](const LexicalScope* scope,
                   const std::string& localName) -> Result {
    auto result = finder(scope, localName);
    return result && filter.admit(result) ? result : Result{};
  };
  auto result = findInScopeChain<Result>(start, name, probe);
  if (!result) {
    filter.finish();
  }
  return result;
}

/** Check qualified enum access without changing the lexical lookup origin.
 * For example, looking up another module's enum does not grant private access.
 * @param context Analysis services for declaration reads and diagnostics.
 * @param origin Lexical scope where lookup began.
 * @param module Module fragment containing the enum.
 * @param found Enum candidate whose visibility must be checked.
 */
template <typename Enum>
void requireQualifiedEnumAccess(const AccessContext& context,
                                const LexicalScope& origin,
                                const LexicalScope* module, const Enum& found) {
  AccessFilter filter(context, origin);
  for (auto* scope = module; scope && scope->getType() == ScopeType::Module;
       scope = scope->parent) {
    if (isLibraryScope(scope->scopeName)) {
      continue;
    }
    filter.admit(static_cast<const ModuleScope&>(*scope));
  }
  filter.admit(found);
  filter.finish();
}

}  // namespace

LexicalScope* LexicalScope::lookupParent() const {
  if (isLibraryScope(scopeName) && getType() != ScopeType::Import) {
    return nullptr;
  }
  return parent;
}

bool LexicalScope::hasSymbol(const std::string& name) const {
  const auto declaration = findNominalDeclaration(name);
  return types_.findClass(declaration, DeclarationState::Registered) ||
         declarations_.isNominalTemplate(declaration, DeclarationKind::Class) ||
         types_.findInterface(declaration, DeclarationState::Registered) ||
         declarations_.isNominalTemplate(declaration,
                                         DeclarationKind::Interface) ||
         types_.findEnum(declaration, DeclarationState::Registered) ||
         declarations_.isNominalTemplate(declaration, DeclarationKind::Enum) ||
         findVariable(name) || !findFunctions(name).empty();
}

bool LexicalScope::hasAccessibleSymbol(const std::string& name,
                                       AccessFilter& filter) const {
  if (const auto candidate = findClass(name);
      candidate && filter.admit(candidate)) {
    return true;
  }
  if (const auto candidate = findGenericClass(name);
      candidate && filter.admit(candidate)) {
    return true;
  }
  if (const auto candidate = findInterface(name);
      candidate && filter.admit(candidate)) {
    return true;
  }
  if (const auto candidate = findGenericInterface(name);
      candidate && filter.admit(candidate)) {
    return true;
  }
  if (const auto candidate = findEnum(name);
      candidate && filter.admit(candidate)) {
    return true;
  }
  if (const auto candidate = findGenericEnum(name);
      candidate && filter.admit(candidate)) {
    return true;
  }
  if (const auto* variable = findVariable(name);
      variable && filter.admit(variable)) {
    return true;
  }
  for (const auto declaration : findFunctions(name)) {
    if (filter.admit(declaration)) {
      return true;
    }
  }
  return false;
}

std::shared_ptr<ClassType> LexicalScope::findClass(
    const std::string& name) const {
  const auto declaration = findNominalDeclaration(name);
  // Template identity views can exist while checking generic signatures. They
  // must not take precedence over the template in source-name lookup.
  if (declaration && !declarations_.getDeclarationRecord(declaration)
                          .getTypeParameters()
                          .empty()) {
    return nullptr;
  }
  return types_.findClass(declaration, DeclarationState::Registered);
}

DeclarationId LexicalScope::findGenericClass(const std::string& name) const {
  const auto declaration = findNominalDeclaration(name);
  return declarations_.isNominalTemplate(declaration, DeclarationKind::Class)
             ? declaration
             : DeclarationId{};
}

std::shared_ptr<InterfaceType> LexicalScope::findInterface(
    const std::string& name) const {
  return types_.findInterface(findNominalDeclaration(name),
                              DeclarationState::Registered);
}

DeclarationId LexicalScope::findGenericInterface(
    const std::string& name) const {
  const auto declaration = findNominalDeclaration(name);
  return declarations_.isNominalTemplate(declaration,
                                         DeclarationKind::Interface)
             ? declaration
             : DeclarationId{};
}

std::shared_ptr<EnumType> LexicalScope::findEnum(
    const std::string& name) const {
  const auto declaration = findNominalDeclaration(name);
  if (declaration && !declarations_.getDeclarationRecord(declaration)
                          .getTypeParameters()
                          .empty()) {
    return nullptr;
  }
  return types_.findEnum(declaration, DeclarationState::Registered);
}

DeclarationId LexicalScope::findGenericEnum(const std::string& name) const {
  const auto declaration = findNominalDeclaration(name);
  return declarations_.isNominalTemplate(declaration, DeclarationKind::Enum)
             ? declaration
             : DeclarationId{};
}

void LexicalScope::collectFunctions(const std::string& name,
                                    std::vector<DeclarationId>& results) const {
  const auto overloads = findFunctions(name);
  results.insert(results.end(), overloads.begin(), overloads.end());
}

std::optional<TypeDeclarationLookup> LexicalScope::lookupTypeDeclaration(
    const AccessContext& context, const std::string& name,
    const AnalysisState& analysis) {
  const auto& declarations = analysis.declarationRegistry;
  AccessFilter filter(context, *this);
  /** Inspect one scope's binding without following its parent or resolving it.
   */
  auto probe = [&](LexicalScope* scope, const std::string& localName)
      -> std::optional<TypeDeclarationLookup> {
    if (scope->typeParameters.contains(localName)) {
      return TypeDeclarationLookup{
          {}, DeclarationKind::TypeParameter, nullptr, scope};
    }
    DeclarationId declaration;
    if (const auto alias = scope->findTypeAliasDeclaration(localName)) {
      declaration = alias;
    } else if (const auto nominal = scope->findNominalDeclaration(localName)) {
      declaration = nominal;
    } else {
      return std::nullopt;
    }
    const auto kind = declarations.getSourceKind(declaration);
    const auto* syntax = analysis.getDeclarationSyntax(declaration);
    if (syntax) {
      const char* kindName = "type alias";
      switch (kind) {
        case DeclarationKind::Class:
          kindName = "class";
          break;
        case DeclarationKind::Interface:
          kindName = "interface";
          break;
        case DeclarationKind::Enum:
          kindName = "enum";
          break;
        default:
          break;
      }
      if (!filter.admitItem({kindName, localName, "", syntax->getVisibility(),
                             declaration})) {
        return std::nullopt;
      }
    } else if (!scope->hasAccessibleSymbol(localName, filter)) {
      return std::nullopt;
    }
    if (kind == DeclarationKind::Alias &&
        analysis.preparedTypeDeclarations.contains(declaration)) {
      syntax = nullptr;
    }
    return TypeDeclarationLookup{
        declaration, kind, syntax,
        analysis.getDeclarationDefinitionScope(declaration)};
  };

  if (const auto dotted = splitDotted(name)) {
    if (auto* module = lookupModuleScope(dotted.modulePath)) {
      for (auto* scope = module; scope && scope->getType() == ScopeType::Module;
           scope = scope->parent) {
        if (!isLibraryScope(scope->scopeName)) {
          filter.admit(static_cast<const ModuleScope&>(*scope));
        }
      }
      auto result = probe(module, dotted.symbol);
      filter.finish();
      return result;
    }
    return std::nullopt;
  }
  auto result =
      findInScopeChain<std::optional<TypeDeclarationLookup>>(this, name, probe);
  if (!result) {
    filter.finish();
  }
  return result;
}

// -------------------------------------------------------------------
// lookupClass — find a class in the scope chain
// -------------------------------------------------------------------
std::shared_ptr<ClassType> LexicalScope::lookupClass(
    const AccessContext& context, const std::string& name) const {
  if (auto dotted = splitDotted(name)) {
    if (auto* modScope = lookupModuleScope(dotted.modulePath)) {
      if (auto found = modScope->findClass(dotted.symbol)) {
        return found;
      }
    }
  }
  return lookupVisibleInScopeChain<std::shared_ptr<ClassType>>(
      this, context, name,
      [](const LexicalScope* scope, const std::string& localName) {
        return scope->findClass(localName);
      });
}

// -------------------------------------------------------------------
// lookupGenericClass — find a generic class in the scope chain
// Uses lookupGenericSymbol-style traversal for module-qualified names
// -------------------------------------------------------------------
DeclarationId LexicalScope::lookupGenericClass(const AccessContext& context,
                                               const std::string& name) const {
  // Handle module-qualified names like "Test.Inner" or "std.Vec"
  if (auto dotted = splitDotted(name)) {
    if (auto* modScope = lookupModuleScope(dotted.modulePath)) {
      if (const auto found = modScope->findGenericClass(dotted.symbol)) {
        return found;
      }
    }
  }

  return lookupVisibleInScopeChain<DeclarationId>(
      this, context, name,
      [](const LexicalScope* scope, const std::string& localName) {
        return scope->findGenericClass(localName);
      });
}

// -------------------------------------------------------------------
// lookupInterface — find an interface in the scope chain
// -------------------------------------------------------------------
std::shared_ptr<InterfaceType> LexicalScope::lookupInterface(
    const AccessContext& context, const std::string& name) const {
  if (auto dotted = splitDotted(name)) {
    if (auto* modScope = lookupModuleScope(dotted.modulePath)) {
      if (auto found = modScope->findInterface(dotted.symbol)) {
        return found;
      }
    }
  }
  return lookupVisibleInScopeChain<std::shared_ptr<InterfaceType>>(
      this, context, name,
      [](const LexicalScope* scope, const std::string& localName) {
        return scope->findInterface(localName);
      });
}

// -------------------------------------------------------------------
// lookupGenericInterface — find a generic interface in the scope chain
// -------------------------------------------------------------------
DeclarationId LexicalScope::lookupGenericInterface(
    const AccessContext& context, const std::string& name) const {
  // Handle module-qualified names like "Test.Inner" or "std.IIterator"
  if (auto dotted = splitDotted(name)) {
    if (auto* modScope = lookupModuleScope(dotted.modulePath)) {
      if (const auto found = modScope->findGenericInterface(dotted.symbol)) {
        return found;
      }
    }
  }

  return lookupVisibleInScopeChain<DeclarationId>(
      this, context, name,
      [](const LexicalScope* scope, const std::string& localName) {
        return scope->findGenericInterface(localName);
      });
}

// -------------------------------------------------------------------
// lookupEnum — find an enum in the scope chain
// -------------------------------------------------------------------
std::shared_ptr<EnumType> LexicalScope::lookupEnum(
    const AccessContext& context, const std::string& name) const {
  if (auto dotted = splitDotted(name)) {
    if (auto* modScope = lookupModuleScope(dotted.modulePath)) {
      if (auto found = modScope->findEnum(dotted.symbol)) {
        requireQualifiedEnumAccess(context, *this, modScope, found);
        return found;
      }
    }
  }
  return lookupVisibleInScopeChain<std::shared_ptr<EnumType>>(
      this, context, name,
      [](const LexicalScope* scope, const std::string& localName) {
        return scope->findEnum(localName);
      });
}

// -------------------------------------------------------------------
// lookupGenericEnum — find a generic enum template in the scope chain
// -------------------------------------------------------------------
DeclarationId LexicalScope::lookupGenericEnum(const AccessContext& context,
                                              const std::string& name) const {
  if (auto dotted = splitDotted(name)) {
    if (auto* modScope = lookupModuleScope(dotted.modulePath)) {
      if (const auto found = modScope->findGenericEnum(dotted.symbol)) {
        requireQualifiedEnumAccess(context, *this, modScope, found);
        return found;
      }
    }
  }
  return lookupVisibleInScopeChain<DeclarationId>(
      this, context, name,
      [](const LexicalScope* scope, const std::string& localName) {
        return scope->findGenericEnum(localName);
      });
}

// -------------------------------------------------------------------
// lookupVariable — find a variable in the scope chain
// -------------------------------------------------------------------
VariableInfo* LexicalScope::lookupVariable(
    const std::string& name, std::optional<SourceLocation> location) {
  const auto requestingModule = getEnclosingModuleId();
  std::optional<ItemRef> denied;
  /** Preserve local lexical access while checking globals against the origin.
   */
  auto admit = [&](VariableInfo& variable) -> VariableInfo* {
    if (!variable.isGlobal) {
      return &variable;
    }
    auto item = accessItem(&variable);
    if (isAccessible(requestingModule, item, declarations_)) {
      return &variable;
    }
    if (!denied) {
      denied = std::move(item);
    }
    return nullptr;
  };
  /** Probe a candidate's own name, including renamed using bindings. */
  auto probe = [&](LexicalScope* scope,
                   const std::string& localName) -> VariableInfo* {
    auto* variable = scope->findVariable(localName);
    return variable ? admit(*variable) : nullptr;
  };
  if (const auto dotted = splitDotted(name)) {
    // Generated variadic bindings such as args.0 are literal lexical names.
    for (auto* scope = this; scope; scope = scope->lookupParent()) {
      if (auto* variable = probe(scope, name)) {
        return variable;
      }
    }
    if (auto* module = lookupModuleScope(dotted.modulePath)) {
      if (auto* variable = probe(module, dotted.symbol)) {
        return variable;
      }
    }
  } else {
    for (auto* scope = this; scope; scope = scope->lookupParent()) {
      if (auto* variable = probe(scope, name)) {
        return variable;
      }
      for (const auto& [childName, child] : scope->getModuleChildren()) {
        if (child && !child->isEmbeddedDependency &&
            child->getType() == ScopeType::Import) {
          if (auto* variable = probe(child.get(), name)) {
            return variable;
          }
        }
      }
      for (const auto& binding : scope->getUsingBindings()) {
        if (binding.sourceScope &&
            (binding.isWildcard || binding.localName == name)) {
          if (auto* variable =
                  probe(binding.sourceScope,
                        binding.isWildcard ? name : binding.sourceName)) {
            return variable;
          }
        }
      }
    }
  }
  if (denied) {
    sun::support::logSemanticError(denialMessage(*denied, declarations_),
                                   location);
  }
  return nullptr;
}

// -------------------------------------------------------------------
// findUnanalyzedGlobal — a global that is used before it is analyzed
// -------------------------------------------------------------------
UnanalyzedGlobal LexicalScope::findUnanalyzedGlobal(
    const std::string& name, const AnalysisState& analysis,
    const ExpressionFacts& expressionFacts) {
  const auto& declarations = analysis.declarationRegistry;
  // Almost every name looked up is a local, a parameter or a function
  if (!declarations.hasGlobalNamed(name)) {
    return {};
  }

  // The nearest scope that knows the name decides: a variable that is
  // already declared there shadows any global further out.
  enum class Probe { Unknown, Declared, Unanalyzed };
  UnanalyzedGlobal unanalyzed;
  auto probe = [&](LexicalScope* scope) {
    const auto* binding = scope->findVariable(name);
    // Blocks have no global namespace, even when their scope path is empty.
    if (!scope->getModuleBindingOwner() &&
        scope->getType() != ScopeType::Import) {
      return binding ? Probe::Declared : Probe::Unknown;
    }
    const auto globalId =
        declarations.findGlobal(QualifiedName(scope->scopePath, name));
    const auto* global = findVariableNode(analysis, globalId);
    // A prepared global binding exposes its declared type, but only completed
    // initializer analysis records expression facts. Preserve dependency and
    // cycle checks even when the binding already exists.
    if (binding && (!global || binding->declarationId !=
                                   declarations.getDeclarationId(*global))) {
      return Probe::Declared;
    }
    if (!global || expressionFacts.get(*global)) {
      return binding ? Probe::Declared : Probe::Unknown;
    }
    unanalyzed = {const_cast<sun::ast::VariableCreationAST*>(global),
                  analysis.getDeclarationDefinitionScope(globalId)};
    return Probe::Unanalyzed;
  };
  for (auto* scope = this; scope != nullptr; scope = scope->lookupParent()) {
    if (Probe result = probe(scope); result != Probe::Unknown) {
      return result == Probe::Unanalyzed ? unanalyzed : UnanalyzedGlobal{};
    }
    for (const auto& [childName, child] : scope->getModuleChildren()) {
      if (!child || child->isEmbeddedDependency ||
          child->getType() != ScopeType::Import) {
        continue;
      }
      if (probe(child.get()) == Probe::Unanalyzed) {
        return unanalyzed;
      }
    }
    for (const auto& binding : scope->getUsingBindings()) {
      if (!binding.sourceScope ||
          (!binding.isWildcard && binding.localName != name)) {
        continue;
      }
      if (probe(binding.sourceScope) == Probe::Unanalyzed) {
        return unanalyzed;
      }
    }
  }
  return {};
}

// -------------------------------------------------------------------
// lookupGenericFunction — find a generic function in the scope chain
// -------------------------------------------------------------------
DeclarationId LexicalScope::lookupGenericFunction(
    const AccessContext& context, const std::string& name) const {
  AccessFilter filter(context, *this);
  auto probe = [&](const LexicalScope* scope,
                   const std::string& sourceName) -> DeclarationId {
    const auto declaration = scope->findGenericFunction(sourceName);
    return declaration && filter.admit(declaration) ? declaration
                                                    : DeclarationId{};
  };
  for (auto* scope = this; scope; scope = scope->parent) {
    if (auto result = probe(scope, name)) {
      return result;
    }
    for (const auto& [moduleName, child] : scope->getModuleChildren()) {
      if (!child || child->isEmbeddedDependency ||
          child->getType() != ScopeType::Import) {
        continue;
      }
      if (auto result = probe(child.get(), name)) {
        return result;
      }
      for (const auto& [subName, subChild] : child->getModuleChildren()) {
        if (subChild && subChild->getType() == ScopeType::Module) {
          if (auto result = probe(subChild.get(), name)) {
            return result;
          }
        }
      }
    }
    for (const auto& binding : scope->getUsingBindings()) {
      if (!binding.sourceScope ||
          (!binding.isWildcard && binding.localName != name)) {
        continue;
      }
      if (auto result = probe(binding.sourceScope,
                              binding.isWildcard ? name : binding.sourceName)) {
        return result;
      }
    }
  }
  filter.finish();
  return {};
}

// -------------------------------------------------------------------
// getAllFunctions — collect all overloads of a function name
// -------------------------------------------------------------------
std::vector<DeclarationId> LexicalScope::getAllFunctions(
    const AccessContext& context, const std::string& name) const {
  std::vector<DeclarationId> results;

  // Track seen signatures to avoid duplicates
  std::unordered_set<CallableSignature,
                     sun::semantic_analysis::CallableSignatureHash>
      seenSignatures;
  auto addIfUnique = [&](DeclarationId id) {
    const auto info = context.readCallable(id);
    CallableSignature sig{name, info.paramTypes};
    if (seenSignatures.insert(sig).second) {
      results.push_back(id);
    }
  };

  std::vector<DeclarationId> allResults;

  auto collectFrom = [&](const LexicalScope* s) {
    s->collectFunctions(name, allResults);
    for (const auto& [childName, child] : s->getModuleChildren()) {
      if (child && !child->isEmbeddedDependency &&
          child->getType() == ScopeType::Import) {
        child->collectFunctions(name, allResults);
        for (const auto& [modName, modChild] : child->getModuleChildren()) {
          if (modChild && modChild->getType() == ScopeType::Module) {
            modChild->collectFunctions(name, allResults);
          }
        }
      }
    }
    for (const auto& binding : s->getUsingBindings()) {
      if (!binding.sourceScope ||
          (!binding.isWildcard && binding.localName != name)) {
        continue;
      }
      binding.sourceScope->collectFunctions(
          binding.isWildcard ? name : binding.sourceName, allResults);
    }
  };

  for (auto* s = this; s != nullptr; s = s->parent) {
    collectFrom(s);
  }

  AccessFilter filter(context, *this);
  for (const auto& info : allResults) {
    if (filter.admit(info)) {
      addIfUnique(info);
    }
  }
  if (results.empty()) {
    filter.finish();
  }
  return results;
}

// -------------------------------------------------------------------
// lookupFunction — overload resolution
// -------------------------------------------------------------------

// Resolve an overload against this scope's own function table only, without
// walking to parents. Module-qualified calls need this: the callee's scope is
// already known, and walking up from it would let unrelated same-named
// functions in enclosing scopes win.
std::optional<DeclarationId> LexicalScope::lookupFunctionLocal(
    const AccessContext& context, const std::string& name,
    const std::vector<FunctionArgumentType>& argTypes, AccessFilter* filter,
    bool matchAlternatives,
    std::optional<sun::support::SourceLocation> loc) const {
  /** Check visibility using the lookup's retained lexical origin. */
  const auto admit = [&](DeclarationId declaration) {
    return !filter || filter->admit(declaration);
  };

  CallableSignature signature{name, {}};
  for (const auto& argument : argTypes) {
    signature.parameters.push_back(argument.preferred);
  }

  // Exact matches take precedence over compatible parameter conversions.
  const auto exact = findFunction(context, signature);
  if (exact && admit(exact)) {
    return exact;
  }

  std::optional<DeclarationId> alternativeMatch;
  for (const auto id : findFunctions(name)) {
    const auto info = context.readCallable(id);
    // A C-variadic callee only fixes its leading parameters; anything
    // past them is checked by the C side, not here.
    if (info.isCVariadic ? argTypes.size() < info.paramTypes.size()
                         : info.paramTypes.size() != argTypes.size()) {
      continue;
    }
    if (!admit(id)) {
      continue;
    }

    bool compatible = true;
    for (size_t i = 0; i < info.paramTypes.size(); ++i) {
      const auto& argType = argTypes[i].preferred;
      if (!argType || !info.paramTypes[i]) {
        compatible = false;
        break;
      }
      if (info.paramTypes[i]->equals(*argType)) {
        continue;
      }

      // Alternatives were computed by the caller without changing
      // arguments.
      if (matchAlternatives) {
        const auto& alternatives = argTypes[i].alternatives;
        if (std::any_of(alternatives.begin(), alternatives.end(),
                        [&](const sun::types::TypePtr& type) {
                          return type && info.paramTypes[i]->equals(*type);
                        })) {
          continue;
        }
      }

      if (sun::types::argumentAccepts(argType, info.paramTypes[i],
                                      isIntrinsic(name))) {
        continue;
      }

      compatible = false;
      break;
    }

    if (compatible) {
      if (!matchAlternatives) {
        return id;
      }
      if (alternativeMatch) {
        sun::support::logAndThrowError(
            "Ambiguous overload of '" + name +
                "' for integer literal arguments; add a type suffix",
            loc);
      }
      alternativeMatch = id;
    }
  }
  return alternativeMatch;
}

std::optional<DeclarationId> LexicalScope::lookupFunction(
    const AccessContext& context, const std::string& name,
    const std::vector<FunctionArgumentType>& argTypes,
    std::optional<sun::support::SourceLocation> loc) const {
  AccessFilter filter(context, *this);
  bool matchAlternatives = false;
  auto findInScope =
      [&](const LexicalScope* scope,
          const std::string& sourceName) -> std::optional<DeclarationId> {
    return scope->lookupFunctionLocal(context, sourceName, argTypes, &filter,
                                      matchAlternatives, loc);
  };

  // One scope plus its import children and using bindings
  auto searchScope =
      [&](const LexicalScope* s) -> std::optional<DeclarationId> {
    auto result = findInScope(s, name);
    if (result) {
      return result;
    }
    for (const auto& [childName, child] : s->getModuleChildren()) {
      if (child && !child->isEmbeddedDependency &&
          child->getType() == ScopeType::Import) {
        result = findInScope(child.get(), name);
        if (result) {
          return result;
        }
        for (const auto& [modName, modChild] : child->getModuleChildren()) {
          if (modChild && modChild->getType() == ScopeType::Module) {
            result = findInScope(modChild.get(), name);
            if (result) {
              return result;
            }
          }
        }
      }
    }
    for (const auto& binding : s->getUsingBindings()) {
      if (!binding.sourceScope ||
          (!binding.isWildcard && binding.localName != name)) {
        continue;
      }
      result = findInScope(binding.sourceScope,
                           binding.isWildcard ? name : binding.sourceName);
      if (result) {
        return result;
      }
    }
    return std::nullopt;
  };

  // Walk the scope chain (generic bodies are analyzed inside their
  // definition scope, so the chain already contains their module)
  for (auto* s = this; s != nullptr; s = s->parent) {
    if (auto result = searchScope(s)) {
      return result;
    }
  }

  // Preserve ordinary matches throughout the scope chain before considering
  // alternative types. Reuse the same visibility and conversion rules.
  if (std::any_of(argTypes.begin(), argTypes.end(),
                  [](const FunctionArgumentType& arg) {
                    return !arg.alternatives.empty();
                  })) {
    matchAlternatives = true;
    for (auto* s = this; s != nullptr; s = s->parent) {
      if (auto result = searchScope(s)) {
        return result;
      }
    }
  }

  filter.finish();
  return std::nullopt;
}

// -------------------------------------------------------------------
// lookupModuleScope — find a module scope by dot-separated path
// -------------------------------------------------------------------
LexicalScope* LexicalScope::lookupModuleScope(
    const std::string& dotPath) const {
  if (dotPath.empty()) {
    return nullptr;
  }
  const auto* root = this;
  while (root->parent) {
    root = root->parent;
  }
  if (dotPath.starts_with("$")) {
    auto it = root->namedModuleFragments_.find(dotPath);
    return it == root->namedModuleFragments_.end() ? nullptr : it->second;
  }

  // Helper to find a segment in a scope, traversing through library scopes
  std::function<LexicalScope*(const LexicalScope&, const std::string&)>
      findInScope = [&](const LexicalScope& scope,
                        const std::string& segment) -> LexicalScope* {
    const auto modules = scope.getModuleChildren();
    auto it = modules.find(segment);
    if (it != modules.end()) {
      return it->second.get();
    }

    // Search inside library/import scopes (transparent lookup)
    LexicalScope* found = nullptr;
    for (const auto& [modName, child] : modules) {
      if (!child) {
        continue;
      }
      if (child->isEmbeddedDependency || !isLibraryScope(modName)) {
        continue;
      }

      const auto nestedModules = child->getModuleChildren();
      auto childIt = nestedModules.find(segment);
      if (childIt != nestedModules.end()) {
        if (!found) {
          found = childIt->second.get();
        }
      }

      auto* nested = findInScope(*child, segment);
      if (nested && !found) {
        found = nested;
      }
    }
    return found;
  };

  for (auto* s = this; s != nullptr; s = s->parent) {
    const LexicalScope* current = s;
    std::string segment;
    std::istringstream stream(dotPath);
    bool resolved = true;
    while (std::getline(stream, segment, '.')) {
      auto* found = findInScope(*current, segment);
      if (!found) {
        resolved = false;
        break;
      }
      current = found;
    }
    if (resolved) {
      return const_cast<LexicalScope*>(current);
    }
  }
  return nullptr;
}

// -------------------------------------------------------------------
// getActiveUsingStatements — collect all using statements from scope chain
// -------------------------------------------------------------------
std::vector<UsingStatementInfo> LexicalScope::getActiveUsingStatements() const {
  std::vector<UsingStatementInfo> result;
  for (auto* s = this; s != nullptr; s = s->parent) {
    for (const auto& statement : s->usingStatements_) {
      result.push_back(statement);
    }
  }
  return result;
}

// -------------------------------------------------------------------
// getCurrentScopePath — get module path segments for current position
// -------------------------------------------------------------------
std::vector<std::string> LexicalScope::getCurrentScopePath() const {
  // Walk up to find the nearest scope with a scopePath (Module or Import)
  for (auto* s = this; s != nullptr; s = s->parent) {
    if (!s->scopePath.empty()) {
      return s->scopePath;
    }
  }
  return {};
}

// -------------------------------------------------------------------
// isModuleName — check if a name refers to a module
// -------------------------------------------------------------------
bool LexicalScope::isModuleName(const std::string& name) const {
  if (lookupModuleScope(name)) {
    return true;
  }
  for (auto* s = this; s != nullptr; s = s->parent) {
    // Direct child module
    if (s->getModuleChildren().count(name) > 0) {
      return true;
    }
    // Search inside import/library scopes
    for (const auto& [modName, child] : s->getModuleChildren()) {
      if (!child) {
        continue;
      }
      if (!child->isEmbeddedDependency &&
          (child->getType() == ScopeType::Import || isLibraryScope(modName))) {
        if (child->getModuleChildren().count(name) > 0) {
          return true;
        }
      }
    }
  }
  return false;
}

// -------------------------------------------------------------------
// resolveNameWithUsings — resolve a name through module scopes and usings
// -------------------------------------------------------------------

std::vector<LexicalScope*> LexicalScope::collectModuleScopes(
    const std::string& dotPath) const {
  std::vector<LexicalScope*> results;
  if (dotPath.empty()) {
    return results;
  }
  bool pinned = dotPath.starts_with("$");
  if (pinned) {
    if (auto* scope = lookupModuleScope(dotPath)) {
      results.push_back(scope);
    }
    return results;
  }

  auto addUnique = [&results](LexicalScope* scope) {
    if (std::none_of(results.begin(), results.end(), [&](const auto* found) {
          return found->getEnclosingModuleId() == scope->getEnclosingModuleId();
        })) {
      results.push_back(scope);
    }
  };

  std::set<const LexicalScope*> visitedScopes;

  std::function<void(const LexicalScope&, const std::string&,
                     std::vector<LexicalScope*>&)>
      findAllInScope = [&](const LexicalScope& scope,
                           const std::string& segment,
                           std::vector<LexicalScope*>& out) {
        if (segment.find('(') != std::string::npos) {
          return;
        }
        if (visitedScopes.count(&scope)) {
          return;
        }
        visitedScopes.insert(&scope);

        const auto modules = scope.getModuleChildren();
        auto it = modules.find(segment);
        if (it != modules.end() && !isLibraryScope(segment)) {
          out.push_back(it->second.get());
        }

        for (const auto& [modName, child] : modules) {
          if (!child || child->isEmbeddedDependency ||
              !isLibraryScope(modName)) {
            continue;
          }
          const auto nestedModules = child->getModuleChildren();
          auto childIt = nestedModules.find(segment);
          if (childIt != nestedModules.end()) {
            out.push_back(childIt->second.get());
          }
          findAllInScope(*child, segment, out);
        }
      };

  auto collectForPath = [&](const std::string& path) {
    std::vector<LexicalScope*> currentScopes;

    for (auto* s = this; s != nullptr; s = s->parent) {
      std::string segment;
      std::istringstream stream(path);
      bool firstSegment = true;
      std::vector<LexicalScope*> segScopes;

      while (std::getline(stream, segment, '.')) {
        segScopes.clear();
        if (firstSegment) {
          findAllInScope(*s, segment, segScopes);
          firstSegment = false;
        } else {
          std::vector<LexicalScope*> nextScopes;
          for (auto* prevScope : currentScopes) {
            const auto nestedModules = prevScope->getModuleChildren();
            auto it2 = nestedModules.find(segment);
            if (it2 != nestedModules.end()) {
              nextScopes.push_back(it2->second.get());
            }
          }
          segScopes = std::move(nextScopes);
        }
        currentScopes = std::move(segScopes);
      }

      for (auto* scope : currentScopes) {
        addUnique(scope);
      }

      for (const auto& binding : s->getUsingBindings()) {
        if (!binding.sourceScope || !binding.isWildcard) {
          continue;
        }
        if (binding.sourceScope->scopeName == path) {
          addUnique(binding.sourceScope);
        }
      }
    }
  };

  collectForPath(dotPath);

  // Also collect parent module scopes
  std::string parentPath = dotPath;
  size_t lastDot = parentPath.rfind('.');
  while (lastDot != std::string::npos) {
    parentPath = parentPath.substr(0, lastDot);
    collectForPath(parentPath);
    lastDot = parentPath.rfind('.');
  }

  return results;
}

QualifiedName LexicalScope::resolveNameWithUsings(
    const AccessContext& context, const std::string& name) const {
  // Handle qualified (dotted) names like "std.String"
  if (auto dotted = splitDotted(name)) {
    if (auto* modScope = lookupModuleScope(dotted.modulePath)) {
      AccessFilter qualifiedFilter(context, *this);
      if (modScope->hasAccessibleSymbol(dotted.symbol, qualifiedFilter)) {
        return QualifiedName(modScope->scopePath, dotted.symbol);
      }
      qualifiedFilter.finish();
    }
  }
  AccessFilter filter(context, *this);

  // Collect ALL candidate matches
  std::map<std::vector<std::string>,
           std::pair<std::vector<std::string>, LexicalScope*>>
      candidates;

  auto addCandidate = [&](LexicalScope* scope) {
    auto visPath = visibleModulePath(scope->scopePath);
    if (candidates.find(visPath) == candidates.end()) {
      candidates[visPath] = {scope->scopePath, scope};
    }
  };

  auto visiblePath = visibleModulePath(scopePath);

  // 1. Check enclosing module scopes by walking up the parent chain
  for (auto* s = this; s != nullptr; s = s->parent) {
    if (s->getType() == ScopeType::Module &&
        s->hasAccessibleSymbol(name, filter)) {
      addCandidate(const_cast<LexicalScope*>(s));
    }
  }

  // 2. If inside a module, check the module scope hierarchy via path lookup
  if (!visiblePath.empty()) {
    std::string visPathStr = QualifiedName::joinPath(visiblePath);
    auto allScopes = collectModuleScopes(visPathStr);
    for (auto* modScope : allScopes) {
      if (modScope->hasAccessibleSymbol(name, filter)) {
        addCandidate(modScope);
      }
    }
  }

  // 3. Check using statements
  auto activeStatements = getActiveUsingStatements();
  for (const auto& statement : activeStatements) {
    if (!statement.isWildcard && statement.target != name) {
      continue;
    }

    auto allScopes = collectModuleScopes(statement.namespacePath);
    for (auto* modScope : allScopes) {
      if (modScope->hasAccessibleSymbol(name, filter)) {
        addCandidate(modScope);
      }
    }
  }

  // 4. Check global scope (functions/classes defined outside any module)
  const LexicalScope* rootScope = this;
  while (rootScope->parent != nullptr) {
    rootScope = rootScope->parent;
  }
  if (rootScope->getType() == ScopeType::Global &&
      rootScope->hasAccessibleSymbol(name, filter)) {
    std::vector<std::string> emptyPath;
    if (candidates.find(emptyPath) == candidates.end()) {
      candidates[emptyPath] = {emptyPath, const_cast<LexicalScope*>(rootScope)};
    }
  }

  // Check for ambiguity
  if (candidates.size() > 1) {
    std::string paths;
    for (const auto& [visPath, info] : candidates) {
      if (!paths.empty()) {
        paths += " or ";
      }
      paths += visPath.empty() ? "<global>" : QualifiedName::joinPath(visPath);
    }
    sun::support::logAndThrowError("Ambiguous reference to '" + name +
                                   "'. Could be: " + paths);
  }

  // Return the single match, or unqualified name if no match
  if (candidates.size() == 1) {
    const auto& [visPath, info] = *candidates.begin();
    // If the symbol is a unique function in the matched scope, return its
    // source qualified name.
    if (info.second) {
      if (const auto overloads = info.second->findFunctions(name);
          overloads.size() == 1) {
        const auto qualifiedName =
            context.readCallable(overloads.front()).qualifiedName;
        if (!qualifiedName.empty()) {
          return qualifiedName;
        }
      }
    }
    return QualifiedName(info.first, name);
  }

  // No match found: report a private candidate if that is all there was,
  // otherwise return the unqualified name
  filter.finish();
  return QualifiedName(std::vector<std::string>{}, name);
}

// -------------------------------------------------------------------
// lookupQualifiedFunction — find a module-qualified function
// -------------------------------------------------------------------
DeclarationId LexicalScope::lookupQualifiedFunction(
    const AccessContext& context, const std::string& qualifiedName) const {
  // Qualified only: an unqualified name is not this function's business
  auto dotted = splitDotted(qualifiedName);
  if (!dotted) {
    return {};
  }

  auto* modScope = lookupModuleScope(dotted.modulePath);
  if (!modScope) {
    return {};
  }

  // Search for function by name in the module scope
  AccessFilter filter(context, *this);
  for (const auto declaration : modScope->findFunctions(dotted.symbol)) {
    if (filter.admit(declaration)) {
      return declaration;
    }
  }

  filter.finish();
  return {};
}

}  // namespace sun::semantic_analysis
