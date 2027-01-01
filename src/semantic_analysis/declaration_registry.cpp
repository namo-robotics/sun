/** @file Central declaration identity registration and artifact derivation. */
#include "semantic_analysis/declaration_registry.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/records/alias_declaration_record.h"
#include "semantic_analysis/declarations/records/binding_declaration_record.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/declarations/records/field_declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/interface_declaration_record.h"
#include "semantic_analysis/declarations/records/lambda_declaration_record.h"
#include "semantic_analysis/declarations/records/lifetime_parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/module_declaration_record.h"
#include "semantic_analysis/declarations/records/parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/reference_declaration_record.h"
#include "semantic_analysis/declarations/records/type_parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/persistent_id.h"
#include "support/error.h"
#include "support/topological_sort.h"

/** Resolves declarations and constructs semantic units. */
namespace sun::semantic_analysis {

void DeclarationRegistry::validateDeclarationPreparation() const {
  for (const auto& entry : entries_) {
    switch (entry.state) {
      case DeclarationState::Pending:
      case DeclarationState::Resolving:
      case DeclarationState::Defining:
      case DeclarationState::Failed:
        logAndThrowError(
            "Cannot finish declaration preparation with an unresolved or "
            "failed declaration: " +
            (entry.declaration ? entry.declaration->name
                               : "<reserved declaration>"));
      case DeclarationState::Registered:
      case DeclarationState::Declared:
      case DeclarationState::Defined:
        break;
    }
  }
}

void DeclarationRegistry::freezeRegistration() {
  if (isRegistrationFrozen()) {
    return;
  }
  validateDeclarationPreparation();
  preparedDeclarationCount_ = entries_.size();
}

void DeclarationRegistry::requireMutableRegistration(DeclarationId id) const {
  const auto position = getDeclarationPosition(id);
  if (isRegistrationFrozen() && position < *preparedDeclarationCount_) {
    logAndThrowError("Declaration registration metadata is frozen");
  }
}

void DeclarationRegistry::validateParameters(
    DeclarationId owner, const std::vector<DeclarationId>& parameters,
    DeclarationKind kind) const {
  std::unordered_set<DeclarationId> seen;
  for (const auto id : parameters) {
    const auto& parameter = getDeclarationRecord(id);
    if (parameter.getKind() != kind || parameter.owner != owner ||
        !seen.insert(id).second) {
      logAndThrowError("Invalid declaration parameter relationship");
    }
  }
}

void DeclarationRegistry::setTypeParameters(
    DeclarationId id, std::vector<DeclarationId> parameters) {
  auto& record = getMutableDeclarationRecord<GenericDeclarationRecord>(id);
  if (record.typeParameters == parameters) {
    return;
  }
  requireMutableRegistration(id);
  validateParameters(id, parameters, DeclarationKind::TypeParameter);
  record.typeParameters = std::move(parameters);
}

void DeclarationRegistry::setLifetimeParameters(
    DeclarationId id, std::vector<DeclarationId> parameters) {
  auto& record = getMutableDeclarationRecord<GenericDeclarationRecord>(id);
  if (record.lifetimeParameters == parameters) {
    return;
  }
  requireMutableRegistration(id);
  validateParameters(id, parameters, DeclarationKind::LifetimeParameter);
  record.lifetimeParameters = std::move(parameters);
}

void DeclarationRegistry::setCallableParameters(
    DeclarationId id, std::vector<DeclarationId> parameters, size_t fixedCount,
    DeclarationId variadic) {
  auto& record = getMutableDeclarationRecord<CallableDeclarationRecord>(id);
  if (record.parameters == parameters &&
      record.fixedParameterCount == fixedCount &&
      record.variadicParameter == variadic) {
    return;
  }
  requireMutableRegistration(id);
  if (fixedCount > parameters.size() ||
      (!variadic && fixedCount != parameters.size()) ||
      (variadic && std::find(parameters.begin(), parameters.end(), variadic) !=
                       parameters.end())) {
    logAndThrowError("Invalid callable parameter layout");
  }
  validateParameters(id, parameters, DeclarationKind::Parameter);
  if (variadic) {
    validateParameters(id, {variadic}, DeclarationKind::Parameter);
  }
  record.parameters = std::move(parameters);
  record.fixedParameterCount = fixedCount;
  record.variadicParameter = variadic;
}

void DeclarationRegistry::setClassHasGenericMethods(DeclarationId id,
                                                    bool hasGenericMethods) {
  auto& record = getMutableDeclarationRecord<ClassDeclarationRecord>(id);
  if (record.hasGenericMethods == hasGenericMethods) {
    return;
  }
  requireMutableRegistration(id);
  record.hasGenericMethods = hasGenericMethods;
}

void DeclarationRegistry::validateFunctionTemplateRegistration(
    DeclarationId id) const {
  const auto& record = getDeclarationRecord<FunctionDeclarationRecord>(id);
  if (record.definition != DefinitionKind::Template) {
    requireMutableRegistration(id);
  }
}

void DeclarationRegistry::markFunctionTemplate(DeclarationId id) {
  auto& record = getMutableDeclarationRecord<FunctionDeclarationRecord>(id);
  if (record.definition == DefinitionKind::Template) {
    return;
  }
  requireMutableRegistration(id);
  record.definition = DefinitionKind::Template;
}

bool DeclarationRegistry::isNominalTemplate(DeclarationId id,
                                            DeclarationKind kind) const {
  if (!id) {
    return false;
  }
  const auto& record = getDeclarationRecord(id);
  if (record.getKind() != kind) {
    return false;
  }
  switch (kind) {
    case DeclarationKind::Class:
      return !record.getTypeParameters().empty() ||
             static_cast<const ClassDeclarationRecord&>(record)
                 .hasGenericMethods;
    case DeclarationKind::Interface:
    case DeclarationKind::Enum:
      return !record.getTypeParameters().empty();
    default:
      return false;
  }
}

const ModuleLookupMetadata& DeclarationRegistry::getModuleLookupMetadata(
    DeclarationId module) const {
  validateBindingModule(module);
  const auto found = moduleLookupMetadata_.find(module);
  static const ModuleLookupMetadata empty;
  return found == moduleLookupMetadata_.end() ? empty : *found->second;
}

const ModuleLookupMetadata& DeclarationRegistry::prepareModuleLookupMetadata(
    DeclarationId module) {
  return prepareMutableModuleLookupMetadata(module);
}

ModuleLookupMetadata& DeclarationRegistry::prepareMutableModuleLookupMetadata(
    DeclarationId module) {
  validateBindingModule(module);
  const auto found = moduleLookupMetadata_.find(module);
  if (found != moduleLookupMetadata_.end()) {
    return *found->second;
  }
  if (isRegistrationFrozen()) {
    logAndThrowError(
        "Cannot prepare module lookup metadata after module bindings "
        "are frozen");
  }
  auto metadata = std::make_shared<ModuleLookupMetadata>();
  return *moduleLookupMetadata_.emplace(module, std::move(metadata))
              .first->second;
}

void DeclarationRegistry::registerModuleVariable(DeclarationId module,
                                                 const std::string& name,
                                                 VariableInfo info) {
  requireMutableModuleName(name);
  registerModuleBinding(module, name, info.declarationId);
  prepareMutableModuleLookupMetadata(module).variables.emplace(
      info.declarationId, std::move(info));
}

void DeclarationRegistry::setModuleVariableMetadata(DeclarationId module,
                                                    const QualifiedName& name,
                                                    Visibility visibility,
                                                    bool isCExtern,
                                                    DeclarationId declaration) {
  const auto& variables = getModuleLookupMetadata(module).variables;
  const auto found = variables.find(declaration);
  if (found == variables.end() ||
      getDeclarationRecord(declaration).name != name.baseName) {
    logAndThrowError("Module variable metadata requires its prepared binding");
  }
  const auto& info = found->second;
  if (info.visibility == visibility && info.isCExtern == isCExtern &&
      info.qualifiedName == name) {
    return;
  }
  requireMutableModuleName(name.baseName);
  auto& mutableInfo =
      prepareMutableModuleLookupMetadata(module).variables.at(declaration);
  mutableInfo.visibility = visibility;
  mutableInfo.isCExtern = isCExtern;
  mutableInfo.qualifiedName = name;
}

void DeclarationRegistry::setModuleVisibility(
    DeclarationId module, Visibility visibility,
    std::optional<sun::support::SourceLocation> location) {
  const auto& previous = getModuleLookupMetadata(module).visibility;
  if (previous && *previous == visibility) {
    return;
  }
  const auto& name = getDeclarationRecord(module).name;
  requireMutableModuleName(name);
  if (previous) {
    sun::support::logSemanticError(
        "module '" + name + "' was previously declared " +
            visibilityKeyword(*previous) +
            "; all declarations of a module must agree on its visibility",
        location);
  }
  prepareMutableModuleLookupMetadata(module).visibility = visibility;
}

std::map<std::string, DeclarationId> DeclarationRegistry::getChildModules(
    DeclarationId module) const {
  std::map<std::string, DeclarationId> children;
  for (auto it = moduleBindings_.lower_bound({module, ""});
       it != moduleBindings_.end() && it->first.first == module; ++it) {
    for (auto declaration : it->second) {
      if (getSourceKind(declaration) == DeclarationKind::Module) {
        children.emplace(it->first.second, declaration);
      }
    }
  }
  return children;
}

void DeclarationRegistry::validateBindingModule(DeclarationId module) const {
  if (module && getSourceKind(module) != DeclarationKind::Module) {
    logAndThrowError("Module binding requires a module declaration local ID");
  }
}

void DeclarationRegistry::registerModuleAlias(DeclarationId module,
                                              const std::string& name,
                                              DeclarationId target) {
  validateBindingModule(module);
  if (!target || getSourceKind(target) != DeclarationKind::Module ||
      name.empty()) {
    logAndThrowError(
        "Module alias requires a source name and a module declaration");
  }
  const auto found = moduleBindings_.find({module, name});
  if (found != moduleBindings_.end() &&
      std::find(found->second.begin(), found->second.end(), target) !=
          found->second.end()) {
    return;
  }
  requireMutableModuleName(name);
  moduleBindings_[{module, name}].push_back(target);
}

void DeclarationRegistry::requireMutableModuleName(
    const std::string& name) const {
  if (isRegistrationFrozen()) {
    logAndThrowError("Cannot change module name '" + name +
                     "' after module bindings are frozen");
  }
}

void DeclarationRegistry::registerModuleBinding(DeclarationId module,
                                                const std::string& name,
                                                DeclarationId declaration,
                                                DeclarationId previous) {
  validateBindingModule(module);
  const auto& record = getDeclarationRecord(declaration);
  if (name.empty()) {
    logAndThrowError("Module binding requires a nonempty source name");
  }
  if (record.owner != module) {
    logAndThrowError("Module binding requires a direct member of its module");
  }
  switch (record.getSourceKind()) {
    case DeclarationKind::Module:
    case DeclarationKind::Function:
    case DeclarationKind::Class:
    case DeclarationKind::Interface:
    case DeclarationKind::Enum:
    case DeclarationKind::Variable:
    case DeclarationKind::Reference:
    case DeclarationKind::Alias:
      break;
    default:
      logAndThrowError("Declaration kind cannot introduce a module binding");
  }
  if (previous) {
    const auto found = moduleBindings_.find({module, name});
    if (found == moduleBindings_.end()) {
      logAndThrowError("Replaced module binding must already be registered");
    }
    auto& candidates = found->second;
    const auto replaced =
        std::find(candidates.begin(), candidates.end(), previous);
    if (replaced == candidates.end()) {
      logAndThrowError("Replaced module binding must already be registered");
    }
    if (previous == declaration) {
      return;
    }
    if (std::find(candidates.begin(), candidates.end(), declaration) !=
        candidates.end()) {
      logAndThrowError("Replacement module binding is already registered");
    }
    requireMutableModuleName(name);
    *replaced = declaration;
    return;
  }
  const auto found = moduleBindings_.find({module, name});
  if (found != moduleBindings_.end() &&
      std::find(found->second.begin(), found->second.end(), declaration) !=
          found->second.end()) {
    return;
  }
  requireMutableModuleName(name);
  moduleBindings_[{module, name}].push_back(declaration);
}

std::vector<DeclarationId> DeclarationRegistry::lookupModuleBindings(
    DeclarationId module, const std::string& name) const {
  validateBindingModule(module);
  const auto found = moduleBindings_.find({module, name});
  return found == moduleBindings_.end() ? std::vector<DeclarationId>{}
                                        : found->second;
}

void DeclarationRegistry::retainModuleBindings(
    const DeclarationRegistry& source) {
  moduleBindings_.clear();
  for (const auto& [key, candidates] : source.moduleBindings_) {
    if (key.first &&
        (!contains(key.first) ||
         !entries_[getDeclarationPosition(key.first)].declaration)) {
      continue;
    }
    for (auto declaration : candidates) {
      if (contains(declaration) &&
          entries_[getDeclarationPosition(declaration)].declaration) {
        moduleBindings_[key].push_back(declaration);
      }
    }
  }
}

bool DeclarationRegistry::isDeclarationDeclared(DeclarationId id) const {
  const auto state = getDeclarationState(id);
  return state == DeclarationState::Declared ||
         state == DeclarationState::Defining ||
         state == DeclarationState::Defined;
}

void DeclarationRegistry::setDeclarationState(DeclarationId id,
                                              DeclarationState state) {
  auto& current = entries_[getDeclarationPosition(id)].state;
  if ((state == DeclarationState::Declared && isDeclarationDeclared(id)) ||
      (state == DeclarationState::Failed &&
       current == DeclarationState::Failed)) {
    return;
  }
  const bool valid = (current == DeclarationState::Registered &&
                      (state == DeclarationState::Pending ||
                       state == DeclarationState::Failed ||
                       state == DeclarationState::Declared)) ||
                     (current == DeclarationState::Pending &&
                      state == DeclarationState::Resolving) ||
                     (current == DeclarationState::Resolving &&
                      (state == DeclarationState::Declared ||
                       state == DeclarationState::Failed)) ||
                     (current == DeclarationState::Declared &&
                      (state == DeclarationState::Defining ||
                       state == DeclarationState::Failed)) ||
                     (current == DeclarationState::Defining &&
                      (state == DeclarationState::Defined ||
                       state == DeclarationState::Failed));
  if (!valid) {
    logAndThrowError("Invalid declaration contract preparation transition");
  }
  current = state;
}

const std::optional<PersistentDeclarationId>&
DeclarationRegistry::getPersistentId(DeclarationId id) const {
  const auto& entry = entries_[getDeclarationPosition(id)];
  return entry.declaration ? entry.declaration->persistentId
                           : entry.reservedPersistentId;
}

const PersistentDeclarationId& DeclarationRegistry::requirePersistentId(
    DeclarationId id) const {
  const auto& key = getPersistentId(id);
  if (!key) {
    support::logAndThrowError("Declaration has no persistent ID");
  }
  return *key;
}

std::string DeclarationRegistry::getLinkerSymbol(
    DeclarationId id, const std::string& role) const {
  return requirePersistentId(id).symbol(role);
}

DeclarationId DeclarationRegistry::allocateDeclarationId() {
  auto id = createDeclarationId();
  reserveDeclarationId(id);
  return id;
}

void DeclarationRegistry::reserveDeclarationId(DeclarationId id) {
  if (!id) {
    support::logAndThrowError("Cannot register an absent declaration ID");
  }
  if (declarationIdToEntryIndex_.contains(id)) {
    return;
  }
  declarationIdToEntryIndex_.emplace(id, entries_.size());
  ids_.push_back(id);
  entries_.emplace_back();
}

DeclarationId DeclarationRegistry::findDeclarationByPersistentId(
    const PersistentDeclarationId& key) const {
  const auto found = byPersistentId_.find(key);
  return found == byPersistentId_.end() ? DeclarationId{} : found->second;
}

DeclarationId DeclarationRegistry::importPersistentIdentity(
    const PersistentDeclarationId& key) {
  if (auto id = findDeclarationByPersistentId(key)) {
    return id;
  }
  const auto id = allocateDeclarationId();
  bindPersistentId(id, key);
  return id;
}

void DeclarationRegistry::assignPersistentId(
    DeclarationId id, const PersistentDeclarationId& key) {
  if (key.empty()) {
    support::logAndThrowError("Cannot bind an empty persistent ID");
  }
  reserveDeclarationId(id);
  auto& entry = entries_[getDeclarationPosition(id)];
  auto& previous = entry.declaration ? entry.declaration->persistentId
                                     : entry.reservedPersistentId;
  if (previous && *previous != key) {
    support::logAndThrowError(
        "Declaration already has another persistent identity");
  }
  if (auto existing = findDeclarationByPersistentId(key);
      existing && existing != id) {
    support::logAndThrowError(
        "Persistent identity already belongs to another declaration");
  }
  previous = key;
  byPersistentId_.emplace(key, id);
}

void DeclarationRegistry::bindPersistentId(DeclarationId id,
                                           const PersistentDeclarationId& key,
                                           const std::string& bundleHash) {
  reserveDeclarationId(id);
  auto& record = entries_[getDeclarationPosition(id)].declaration;
  if (record && !bundleHash.empty() && !record->bundleHash.empty() &&
      record->bundleHash != bundleHash) {
    support::logAndThrowError("Declaration already belongs to another bundle");
  }
  if (hasPersistentIdentityInputs(id)) {
    auto expected = derivePersistentId(id);
    if (!expected || *expected != key) {
      support::logAndThrowError(
          "Derived persistent ID must be assigned from its resolved inputs");
    }
  }
  assignPersistentId(id, key);
  if (record && !bundleHash.empty()) {
    record->bundleHash = bundleHash;
  }
  propagatePersistentIds(id);
}

void DeclarationRegistry::bindSourceIdentity(DeclarationId id,
                                             const std::string& artifact,
                                             uint64_t ordinal) {
  bindPersistentId(id, PersistentDeclarationId::original(artifact, ordinal),
                   artifact);
}

std::optional<PersistentTypeId> DeclarationRegistry::resolveTypeIdentity(
    const IdentityType& type) const {
  using Kind = IdentityType::Kind;
  if (type.kind == Kind::Unresolved) {
    return {};
  }
  if (type.kind == Kind::Exact) {
    return type.exact;
  }
  if (type.kind == Kind::Nominal) {
    const auto& key = getPersistentId(type.declaration);
    return key ? std::optional{PersistentTypeId::nominal(*key)} : std::nullopt;
  }
  std::vector<PersistentTypeId> children;
  for (const auto& child : type.children) {
    auto key = resolveTypeIdentity(child);
    if (!key) {
      return {};
    }
    children.push_back(*key);
  }
  if (children.empty()) {
    return {};
  }
  switch (type.kind) {
    case Kind::Reference:
      return PersistentTypeId::reference(children.front(), type.isMutable);
    case Kind::Pointer:
      return PersistentTypeId::pointer(children.front(), false);
    case Kind::StaticPointer:
      return PersistentTypeId::pointer(children.front(), true);
    case Kind::Array:
      return PersistentTypeId::array(children.front(), type.dimensions);
    case Kind::Function: {
      auto result = children.front();
      children.erase(children.begin());
      return PersistentTypeId::function(result, children, type.canThrow,
                                        type.isLambda, type.hasRefEnvironment,
                                        type.requiresUnsafe, type.isCVariadic);
    }
    default:
      return {};
  }
}

const std::optional<SpecializationIdentity>&
DeclarationRegistry::getSpecializationIdentity(DeclarationId id) const {
  const auto& entry = entries_[getDeclarationPosition(id)];
  return entry.declaration ? entry.declaration->getSpecializationIdentity()
                           : entry.pendingSpecializationIdentity;
}

bool DeclarationRegistry::hasPersistentIdentityInputs(DeclarationId id) const {
  if (getSpecializationIdentity(id)) {
    return true;
  }
  const auto& record = entries_[getDeclarationPosition(id)].declaration;
  return record && record->generatedOrigin && record->owner;
}

std::optional<PersistentDeclarationId>
DeclarationRegistry::deriveSpecializationId(
    const SpecializationIdentity& identity) const {
  auto origin = getPersistentId(identity.source);
  if (!origin) {
    return {};
  }
  if (identity.enclosing) {
    const auto& enclosing = getPersistentId(identity.enclosing);
    if (!enclosing) {
      return {};
    }
    origin = PersistentDeclarationId::inInstance(*origin, *enclosing);
  }
  std::vector<PersistentTypeId> arguments;
  std::optional<std::vector<PersistentTypeId>> variadic;
  if (identity.variadic) {
    variadic.emplace();
  }
  for (const auto& arg : identity.arguments) {
    auto key = resolveTypeIdentity(arg);
    if (!key) {
      return {};
    }
    arguments.push_back(*key);
  }
  if (identity.variadic) {
    for (const auto& arg : *identity.variadic) {
      auto key = resolveTypeIdentity(arg);
      if (!key) {
        return {};
      }
      variadic->push_back(*key);
    }
  }
  return PersistentDeclarationId::specialization(*origin, arguments, variadic);
}

std::optional<PersistentDeclarationId> DeclarationRegistry::derivePersistentId(
    DeclarationId id) const {
  if (const auto& identity = getSpecializationIdentity(id)) {
    return deriveSpecializationId(*identity);
  }
  const auto& record = getDeclarationRecord(id);
  auto origin = getPersistentId(record.generatedOrigin);
  const auto& owner = getPersistentId(record.owner);
  if (!origin || !owner) {
    return {};
  }
  origin = PersistentDeclarationId::inInstance(*origin, *owner);
  return record.generatedRole.empty()
             ? origin
             : std::optional{PersistentDeclarationId::generated(
                   *origin, record.generatedRole, record.generatedSlot)};
}

void DeclarationRegistry::trackPersistentIdentityDependencies(
    DeclarationId id) {
  std::set<DeclarationId> inputs;
  /** Collect nominal dependencies without expanding their declaration bodies.
   */
  const auto collect = [&](const auto& self, const IdentityType& type) -> void {
    if (type.kind == IdentityType::Kind::Nominal) {
      inputs.insert(type.declaration);
    }
    for (const auto& child : type.children) {
      self(self, child);
    }
  };
  if (const auto& identity = getSpecializationIdentity(id)) {
    inputs.insert(identity->source);
    if (identity->enclosing) {
      inputs.insert(identity->enclosing);
    }
    for (const auto& arg : identity->arguments) {
      collect(collect, arg);
    }
    if (identity->variadic) {
      for (const auto& arg : *identity->variadic) {
        collect(collect, arg);
      }
    }
  } else {
    const auto& record = getDeclarationRecord(id);
    inputs.insert(record.generatedOrigin);
    inputs.insert(record.owner);
  }
  for (auto input : inputs) {
    getPersistentId(input);
    dependents_[input].insert(id);
  }
}

void DeclarationRegistry::propagatePersistentIds(DeclarationId id) {
  std::vector<DeclarationId> pending{id};
  while (!pending.empty()) {
    auto ready = pending.back();
    pending.pop_back();
    for (auto dependent : dependents_[ready]) {
      if (getPersistentId(dependent)) {
        continue;
      }
      if (auto key = derivePersistentId(dependent)) {
        assignPersistentId(dependent, *key);
        pending.push_back(dependent);
      }
    }
  }
}

DeclarationId DeclarationRegistry::registerSpecialization(
    DeclarationId id, DeclarationId origin, DeclarationId enclosing,
    std::vector<IdentityType> arguments,
    std::optional<std::vector<IdentityType>> variadic) {
  reserveDeclarationId(id);
  SpecializationIdentity identity{origin, enclosing, std::move(arguments),
                                  std::move(variadic)};
  const auto key = deriveSpecializationId(identity);
  const auto& assigned = getPersistentId(id);
  if (assigned && (!key || assigned != key)) {
    support::logAndThrowError(
        "Registered declaration key disagrees with its identity inputs");
  }
  if (const auto& previous = getSpecializationIdentity(id)) {
    if (*previous != identity && (!key || assigned != key)) {
      support::logAndThrowError("Declaration identity inputs changed");
    }
    return id;
  }
  if (key) {
    if (auto existing = findDeclarationByPersistentId(*key);
        existing && existing != id) {
      return registerSpecialization(existing, origin, enclosing,
                                    std::move(identity.arguments),
                                    std::move(identity.variadic));
    }
  }
  auto& entry = entries_[getDeclarationPosition(id)];
  auto& destination =
      entry.declaration
          ? getMutableDeclarationRecord<GenericDeclarationRecord>(id)
                .specializationIdentity
          : entry.pendingSpecializationIdentity;
  destination = std::move(identity);
  trackPersistentIdentityDependencies(id);
  if (key) {
    assignPersistentId(id, *key);
    propagatePersistentIds(id);
  }
  return id;
}

/** Keeps import indexing and dependency ordering local to this translation
 * unit. */
namespace {
/** Validate imported identities and kinds, and index their record positions.
 * For example, the first record's persistent ID maps to index zero.
 * @param records Imported declarations to validate before registration.
 * @return Record indices by persistent ID, retaining the first occurrence.
 */
std::unordered_map<std::string, size_t> indexImportRecords(
    const std::vector<LibraryDeclarationRecord>& records) {
  std::unordered_map<std::string, size_t> recordIndexByPersistentId;
  recordIndexByPersistentId.reserve(records.size());
  for (size_t i = 0; i < records.size(); ++i) {
    if (records[i].persistentId.empty()) {
      logAndThrowError("Persistent declaration identity is not assigned");
    }
    if (records[i].kind > static_cast<uint32_t>(DeclarationKind::Alias)) {
      logAndThrowError("Imported declaration has an unknown kind");
    }
    recordIndexByPersistentId.try_emplace(records[i].persistentId, i);
  }
  return recordIndexByPersistentId;
}

/** Order imported records so their owners and modules precede them.
 * For example, an input containing a method before its class visits the class
 * first.
 * @param records Imported declarations whose dependencies must be ordered.
 * @param recordIndexByPersistentId Record positions indexed by persistent ID.
 * @param registry Existing declarations that may satisfy external dependencies.
 * @return Record indices in dependency order. Missing dependencies and cycles
 * report a compilation error without changing the registry.
 */
std::vector<size_t> topologicalSortImportRecords(
    const std::vector<LibraryDeclarationRecord>& records,
    const std::unordered_map<std::string, size_t>& recordIndexByPersistentId,
    const DeclarationRegistry& registry) {
  std::vector<std::vector<size_t>> dependencies(records.size());
  for (size_t i = 0; i < records.size(); ++i) {
    for (const auto* link : {&records[i].owner, &records[i].module}) {
      if (link->empty()) {
        continue;
      }
      auto found = recordIndexByPersistentId.find(*link);
      if (found != recordIndexByPersistentId.end()) {
        dependencies[i].push_back(found->second);
      } else {
        const auto dependencyPersistentId =
            PersistentDeclarationId::fromString(*link);
        const auto dependencyDeclarationId =
            registry.findDeclarationByPersistentId(dependencyPersistentId);
        if (!dependencyDeclarationId) {
          logAndThrowError(
              "Imported declaration refers to a missing owner or module");
        }
      }
    }
  }

  auto order = support::topologicalSort(dependencies);
  if (!order) {
    logAndThrowError("Imported declaration ownership contains a cycle");
  }
  return std::move(*order);
}

}  // namespace

DeclarationId DeclarationRegistry::importLibraryDeclaration(
    const PersistentDeclarationId& key, DeclarationKind kind,
    const std::string& name, DeclarationId owner, DeclarationId module,
    const std::string& bundleHash) {
  const auto existingDeclarationId = findDeclarationByPersistentId(key);
  if (!existingDeclarationId) {
    const auto declarationId =
        kind == DeclarationKind::Module
            ? getOrCreateModule(name, owner)
            : registerDeclaration(kind, name, owner, module);
    bindPersistentId(declarationId, key, bundleHash);
    return declarationId;
  }

  const auto& existingEntry =
      entries_[getDeclarationPosition(existingDeclarationId)];
  if (existingEntry.declaration &&
      getSourceKind(existingDeclarationId) != kind) {
    logAndThrowError("Conflicting imported declaration identity");
  }
  auto importedRecord = createRecord(
      kind == DeclarationKind::Reference ? DeclarationKind::Variable : kind);
  if (kind == DeclarationKind::Reference) {
    static_cast<VariableDeclarationRecord&>(*importedRecord)
        .sourceKindOverride = kind;
  }
  importedRecord->name = name;
  importedRecord->owner = owner;
  importedRecord->module = module;
  importedRecord->bundleHash = bundleHash;
  restoreImportedDeclarationRecord(existingDeclarationId, *importedRecord);
  validateImportedDeclarationRecord(existingDeclarationId, *importedRecord);
  return existingDeclarationId;
}

void DeclarationRegistry::restoreImportedDeclarationRecord(
    DeclarationId declarationId, const DeclarationRecord& importedRecord) {
  const auto declarationPosition = getDeclarationPosition(declarationId);
  auto& storedRecord = entries_[declarationPosition].declaration;
  if (storedRecord) {
    return;
  }

  if (importedRecord.owner) {
    getDeclarationRecord(importedRecord.owner);
  }
  if (importedRecord.module) {
    getDeclarationRecord(importedRecord.module);
  }
  if (importedRecord.getKind() == DeclarationKind::Module) {
    const auto moduleKey = std::pair{importedRecord.owner, importedRecord.name};
    const auto [moduleEntry, inserted] =
        modules_.try_emplace(moduleKey, declarationId);
    if (!inserted && moduleEntry->second != declarationId) {
      logAndThrowError(
          "Imported module already has another declaration identity");
    }
  }
  const auto key = getPersistentId(declarationId);
  storedRecord = importedRecord.clone();
  storedRecord->persistentId = key;
  if (entries_[declarationPosition].pendingSpecializationIdentity) {
    getMutableDeclarationRecord<GenericDeclarationRecord>(declarationId)
        .specializationIdentity =
        std::move(entries_[declarationPosition].pendingSpecializationIdentity);
    entries_[declarationPosition].pendingSpecializationIdentity.reset();
  }
  entries_[declarationPosition].reservedPersistentId.reset();
}

void DeclarationRegistry::validateImportedDeclarationRecord(
    DeclarationId declarationId,
    const DeclarationRecord& importedRecord) const {
  const auto& storedRecord = getDeclarationRecord(declarationId);
  const bool hasMatchingNameAndKind =
      storedRecord.getKind() == importedRecord.getKind() &&
      storedRecord.name == importedRecord.name;
  const bool hasMatchingOwnership =
      storedRecord.owner == importedRecord.owner &&
      storedRecord.module == importedRecord.module &&
      storedRecord.bundleHash == importedRecord.bundleHash;
  const bool isOriginalDeclaration =
      !isSpecialization(declarationId) &&
      !getDeclarationRecord(declarationId).generatedOrigin;
  if (!hasMatchingNameAndKind || !hasMatchingOwnership ||
      !isOriginalDeclaration) {
    logAndThrowError("Conflicting imported declaration identity");
  }
}

void DeclarationRegistry::importLibraryDeclarationRecord(
    const LibraryDeclarationRecord& record) {
  const auto persistentId =
      PersistentDeclarationId::fromString(record.persistentId);
  const auto ownerPersistentId =
      PersistentDeclarationId::fromOptionalString(record.owner);
  const auto modulePersistentId =
      PersistentDeclarationId::fromOptionalString(record.module);
  const auto ownerDeclarationId =
      findDeclarationByPersistentId(ownerPersistentId);
  const auto moduleDeclarationId =
      findDeclarationByPersistentId(modulePersistentId);
  if (!ownerPersistentId.empty() && !ownerDeclarationId) {
    logAndThrowError("Imported declaration owner has not been registered");
  }
  if (!modulePersistentId.empty() && !moduleDeclarationId) {
    logAndThrowError("Imported declaration module has not been registered");
  }
  const auto declarationKind = static_cast<DeclarationKind>(record.kind);
  importLibraryDeclaration(persistentId, declarationKind, record.name,
                           ownerDeclarationId, moduleDeclarationId,
                           record.bundleHash);
}

void DeclarationRegistry::importLibraryDeclarationRecords(
    const std::vector<LibraryDeclarationRecord>& records) {
  const auto recordIndexByPersistentId = indexImportRecords(records);
  const auto order =
      topologicalSortImportRecords(records, recordIndexByPersistentId, *this);

  for (const auto i : order) {
    const auto& record = records[i];
    importLibraryDeclarationRecord(record);
  }
}

std::unique_ptr<DeclarationRecord> DeclarationRegistry::createRecord(
    DeclarationKind kind) {
  switch (kind) {
    case DeclarationKind::Module:
      return std::make_unique<ModuleDeclarationRecord>();
    case DeclarationKind::Function:
      return std::make_unique<FunctionDeclarationRecord>();
    case DeclarationKind::Lambda:
      return std::make_unique<LambdaDeclarationRecord>();
    case DeclarationKind::Class:
      return std::make_unique<ClassDeclarationRecord>();
    case DeclarationKind::Interface:
      return std::make_unique<InterfaceDeclarationRecord>();
    case DeclarationKind::Enum:
      return std::make_unique<EnumDeclarationRecord>();
    case DeclarationKind::Variable:
      return std::make_unique<VariableDeclarationRecord>();
    case DeclarationKind::Reference:
      return std::make_unique<ReferenceDeclarationRecord>();
    case DeclarationKind::Parameter:
      return std::make_unique<ParameterDeclarationRecord>();
    case DeclarationKind::TypeParameter:
      return std::make_unique<TypeParameterDeclarationRecord>();
    case DeclarationKind::LifetimeParameter:
      return std::make_unique<LifetimeParameterDeclarationRecord>();
    case DeclarationKind::Field:
      return std::make_unique<FieldDeclarationRecord>();
    case DeclarationKind::Variant:
      return std::make_unique<VariantDeclarationRecord>();
    case DeclarationKind::Binding:
      return std::make_unique<BindingDeclarationRecord>();
    case DeclarationKind::Alias:
      return std::make_unique<AliasDeclarationRecord>();
  }
  logAndThrowError("Unknown declaration kind");
}

DeclarationId DeclarationRegistry::registerDeclaration(
    DeclarationKind kind, std::string name, DeclarationId owner,
    DeclarationId module, std::optional<SpecializationIdentity> specialization,
    DeclarationId origin, std::string generatedRole, uint64_t generatedSlot) {
  for (auto dependency : {owner, module, origin}) {
    if (dependency) {
      getDeclarationRecord(dependency);
    }
  }
  auto id = allocateDeclarationId();
  auto record = createRecord(
      kind == DeclarationKind::Reference ? DeclarationKind::Variable : kind);
  record->name = std::move(name);
  record->owner = owner;
  record->module = module;
  if (origin && !specialization) {
    record->generatedOrigin = origin;
    record->generatedRole = std::move(generatedRole);
    record->generatedSlot = generatedSlot;
  }
  if (kind == DeclarationKind::Reference) {
    static_cast<VariableDeclarationRecord&>(*record).sourceKindOverride = kind;
  }
  entries_[getDeclarationPosition(id)].declaration = std::move(record);
  id = initializePersistentId(id, specialization);
  return id;
}

std::vector<DeclarationId> DeclarationRegistry::getSourceParameters(
    DeclarationId id) const {
  if (!id) {
    return {};
  }
  const auto* callable =
      dynamic_cast<const CallableDeclarationRecord*>(&getDeclarationRecord(id));
  if (!callable) {
    return {};
  }
  const auto begin = callable->parameters.begin();
  std::vector<DeclarationId> result(begin,
                                    begin + callable->fixedParameterCount);
  if (callable->variadicParameter) {
    result.push_back(callable->variadicParameter);
  }
  return result;
}

std::vector<DeclarationId> DeclarationRegistry::getVariadicParameters(
    DeclarationId id) const {
  const auto& callable =
      dynamic_cast<const CallableDeclarationRecord&>(getDeclarationRecord(id));
  return {callable.parameters.begin() + callable.fixedParameterCount,
          callable.parameters.end()};
}

void DeclarationRegistry::defineDeclaration(DeclarationId id,
                                            const DeclarationRecord& record,
                                            DeclarationState state) {
  auto& entry = entries_[getDeclarationPosition(id)];
  const auto key = getPersistentId(id);
  const auto bundleHash =
      entry.declaration ? entry.declaration->bundleHash : std::string{};
  if (!bundleHash.empty() && !record.bundleHash.empty() &&
      bundleHash != record.bundleHash) {
    logAndThrowError("Definition changed the declaration's artifact ownership");
  }
  // Assign within the existing concrete object so recursive registration does
  // not invalidate references held by frontend callers.
  if (!entry.declaration) {
    entry.declaration = record.clone();
  } else if (entry.declaration.get() != &record) {
    const auto generatedOrigin = entry.declaration->generatedOrigin;
    auto generatedRole = entry.declaration->generatedRole;
    const auto generatedSlot = entry.declaration->generatedSlot;
    const auto sourceKind = entry.declaration->getSourceKind();
    if (entry.declaration->getKind() != record.getKind()) {
      logAndThrowError(
          "Definition changed the registered declaration kind for " +
          entry.declaration->name + " (" +
          std::to_string(static_cast<int>(entry.declaration->getKind())) +
          " to " + std::to_string(static_cast<int>(record.getKind())) + ")");
    }

    auto* generic =
        dynamic_cast<GenericDeclarationRecord*>(entry.declaration.get());
    std::optional<SpecializationIdentity> specializationIdentity;
    std::vector<DeclarationId> typeParameters;
    std::vector<DeclarationId> lifetimeParameters;
    if (generic) {
      specializationIdentity = std::move(generic->specializationIdentity);
      if (record.getTypeParameters().empty()) {
        typeParameters = std::move(generic->typeParameters);
      }
      if (record.getLifetimeParameters().empty()) {
        lifetimeParameters = std::move(generic->lifetimeParameters);
      }
    }

    switch (record.getKind()) {
      case DeclarationKind::Module:
        static_cast<ModuleDeclarationRecord&>(*entry.declaration) =
            static_cast<const ModuleDeclarationRecord&>(record);
        break;
      case DeclarationKind::Function:
        static_cast<FunctionDeclarationRecord&>(*entry.declaration) =
            static_cast<const FunctionDeclarationRecord&>(record);
        break;
      case DeclarationKind::Lambda:
        static_cast<LambdaDeclarationRecord&>(*entry.declaration) =
            static_cast<const LambdaDeclarationRecord&>(record);
        break;
      case DeclarationKind::Class: {
        auto& target = static_cast<ClassDeclarationRecord&>(*entry.declaration);
        auto frontend = std::move(target.frontend);
        const bool hasGenericMethods = target.hasGenericMethods;
        target = static_cast<const ClassDeclarationRecord&>(record);
        target.hasGenericMethods |= hasGenericMethods;
        target.frontend = std::move(frontend);
        break;
      }
      case DeclarationKind::Interface: {
        auto& target =
            static_cast<InterfaceDeclarationRecord&>(*entry.declaration);
        auto frontend = std::move(target.frontend);
        target = static_cast<const InterfaceDeclarationRecord&>(record);
        target.frontend = std::move(frontend);
        break;
      }
      case DeclarationKind::Enum: {
        auto& target = static_cast<EnumDeclarationRecord&>(*entry.declaration);
        auto frontend = std::move(target.frontend);
        target = static_cast<const EnumDeclarationRecord&>(record);
        target.frontend = std::move(frontend);
        break;
      }
      case DeclarationKind::Variable:
        static_cast<VariableDeclarationRecord&>(*entry.declaration) =
            static_cast<const VariableDeclarationRecord&>(record);
        break;
      case DeclarationKind::Reference:
        static_cast<ReferenceDeclarationRecord&>(*entry.declaration) =
            static_cast<const ReferenceDeclarationRecord&>(record);
        break;
      case DeclarationKind::Parameter:
        static_cast<ParameterDeclarationRecord&>(*entry.declaration) =
            static_cast<const ParameterDeclarationRecord&>(record);
        break;
      case DeclarationKind::TypeParameter:
        static_cast<TypeParameterDeclarationRecord&>(*entry.declaration) =
            static_cast<const TypeParameterDeclarationRecord&>(record);
        break;
      case DeclarationKind::LifetimeParameter:
        static_cast<LifetimeParameterDeclarationRecord&>(*entry.declaration) =
            static_cast<const LifetimeParameterDeclarationRecord&>(record);
        break;
      case DeclarationKind::Field:
        static_cast<FieldDeclarationRecord&>(*entry.declaration) =
            static_cast<const FieldDeclarationRecord&>(record);
        break;
      case DeclarationKind::Variant:
        static_cast<VariantDeclarationRecord&>(*entry.declaration) =
            static_cast<const VariantDeclarationRecord&>(record);
        break;
      case DeclarationKind::Binding:
        static_cast<BindingDeclarationRecord&>(*entry.declaration) =
            static_cast<const BindingDeclarationRecord&>(record);
        break;
      case DeclarationKind::Alias:
        static_cast<AliasDeclarationRecord&>(*entry.declaration) =
            static_cast<const AliasDeclarationRecord&>(record);
        break;
    }
    if (specializationIdentity) {
      generic->specializationIdentity = std::move(specializationIdentity);
    }
    if (generatedOrigin) {
      entry.declaration->generatedOrigin = generatedOrigin;
      entry.declaration->generatedRole = std::move(generatedRole);
      entry.declaration->generatedSlot = generatedSlot;
    }
    if (sourceKind != entry.declaration->getKind()) {
      getMutableDeclarationRecord<VariableDeclarationRecord>(id)
          .sourceKindOverride = sourceKind;
    }
    if (generic) {
      if (generic->typeParameters.empty()) {
        generic->typeParameters = std::move(typeParameters);
      }
      if (generic->lifetimeParameters.empty()) {
        generic->lifetimeParameters = std::move(lifetimeParameters);
      }
    }
  }
  if (entry.pendingSpecializationIdentity) {
    getMutableDeclarationRecord<GenericDeclarationRecord>(id)
        .specializationIdentity =
        std::move(entry.pendingSpecializationIdentity);
    entry.pendingSpecializationIdentity.reset();
  }
  entry.declaration->persistentId = key;
  if (entry.declaration->bundleHash.empty()) {
    entry.declaration->bundleHash = bundleHash;
  }
  entry.reservedPersistentId.reset();
  entry.state = state;
}

DeclarationId DeclarationRegistry::getSpecializationOrigin(
    DeclarationId id) const {
  const auto& entry = entries_[getDeclarationPosition(id)];
  if (const auto& identity = getSpecializationIdentity(id)) {
    return identity->source;
  }
  if (entry.declaration && entry.declaration->getSpecialization()) {
    return entry.declaration->getSpecialization()->origin;
  }
  return {};
}

void DeclarationRegistry::buildIndexes() {
  ownedDeclarations_.clear();
  maximumLocalId_ = 0;
  for (size_t index = 0; index < ids_.size(); ++index) {
    const auto id = ids_[index];
    const auto& record = *entries_[index].declaration;
    ownedDeclarations_[record.owner].push_back(id);
    maximumLocalId_ =
        std::max(maximumLocalId_, static_cast<size_t>(id.index()));
  }
}

DeclarationId DeclarationRegistry::initializePersistentId(
    DeclarationId id,
    const std::optional<SpecializationIdentity>& specialization) {
  const auto& candidate = getDeclarationRecord(id);
  DeclarationId canonical = id;
  std::optional<PersistentDeclarationId> generatedKey;
  if (specialization) {
    canonical = registerSpecialization(
        id, specialization->source, specialization->enclosing,
        specialization->arguments, specialization->variadic);
  } else if (candidate.generatedOrigin && candidate.owner) {
    if (candidate.generatedRole.empty() &&
        getSourceKind(id) != getSourceKind(candidate.generatedOrigin)) {
      logAndThrowError(
          "Generated persistent declaration requires an explicit role");
    }
    generatedKey = derivePersistentId(id);
    if (generatedKey) {
      if (auto existing = findDeclarationByPersistentId(*generatedKey)) {
        canonical = existing;
      }
    }
  }
  if (canonical != id) {
    auto& source = entries_[getDeclarationPosition(canonical)].declaration;
    if (!source) {
      const auto key = getPersistentId(canonical);
      source = candidate.clone();
      source->persistentId = key;
      auto& entry = entries_[getDeclarationPosition(canonical)];
      if (entry.pendingSpecializationIdentity) {
        getMutableDeclarationRecord<GenericDeclarationRecord>(canonical)
            .specializationIdentity =
            std::move(entry.pendingSpecializationIdentity);
        entry.pendingSpecializationIdentity.reset();
      }
      entry.reservedPersistentId.reset();
    }
    auto& imported = *source;
    if (imported.getKind() != candidate.getKind() ||
        imported.name != candidate.name || imported.owner != candidate.owner ||
        imported.module != candidate.module) {
      logAndThrowError(
          "Generated declaration conflicts with its imported persistent ID");
    }
    imported.generatedOrigin = candidate.generatedOrigin;
    imported.generatedRole = candidate.generatedRole;
    imported.generatedSlot = candidate.generatedSlot;
    if (const auto* variable =
            dynamic_cast<const VariableDeclarationRecord*>(&candidate)) {
      getMutableDeclarationRecord<VariableDeclarationRecord>(canonical)
          .sourceKindOverride = variable->sourceKindOverride;
    }
    declarationIdToEntryIndex_.erase(id);
    ids_.pop_back();
    entries_.pop_back();
  }
  if (!specialization && hasPersistentIdentityInputs(canonical)) {
    trackPersistentIdentityDependencies(canonical);
    if (generatedKey) {
      assignPersistentId(canonical, *generatedKey);
      propagatePersistentIds(canonical);
    }
  }
  return canonical;
}

std::unique_ptr<DeclarationRegistry> DeclarationRegistry::copyRecords() const {
  auto copy = std::make_unique<DeclarationRegistry>();
  copy->ids_ = ids_;
  copy->declarationIdToEntryIndex_ = declarationIdToEntryIndex_;
  copy->syntaxBindings_ = syntaxBindings_;
  copy->session_ = session_;
  copy->modules_ = modules_;
  copy->moduleBindings_ = moduleBindings_;
  copy->preparedDeclarationCount_ = preparedDeclarationCount_;
  copy->byPersistentId_ = byPersistentId_;
  copy->dependents_ = dependents_;
  copy->globals_ = globals_;
  copy->globalBaseNames_ = globalBaseNames_;
  copy->ownedDeclarations_ = ownedDeclarations_;
  copy->maximumLocalId_ = maximumLocalId_;
  for (const auto& entry : entries_) {
    auto cloned = entry;
    if (entry.declaration) {
      cloned.declaration = entry.declaration->clone();
    }
    copy->entries_.push_back(std::move(cloned));
  }
  return copy;
}

}  // namespace sun::semantic_analysis
