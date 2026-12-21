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
#include <utility>
#include <vector>

#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/declarations/alias_declaration_record.h"
#include "semantic_analysis/program/declarations/binding_declaration_record.h"
#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/program/declarations/enum_declaration_record.h"
#include "semantic_analysis/program/declarations/field_declaration_record.h"
#include "semantic_analysis/program/declarations/function_declaration_record.h"
#include "semantic_analysis/program/declarations/interface_declaration_record.h"
#include "semantic_analysis/program/declarations/lambda_declaration_record.h"
#include "semantic_analysis/program/declarations/lifetime_parameter_declaration_record.h"
#include "semantic_analysis/program/declarations/module_declaration_record.h"
#include "semantic_analysis/program/declarations/parameter_declaration_record.h"
#include "semantic_analysis/program/declarations/reference_declaration_record.h"
#include "semantic_analysis/program/declarations/type_parameter_declaration_record.h"
#include "semantic_analysis/program/declarations/variable_declaration_record.h"
#include "semantic_analysis/program/declarations/variant_declaration_record.h"
#include "support/error.h"
#include "support/topological_sort.h"

/** Resolves declarations and constructs semantic units. */
namespace sun::semantic_analysis {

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
      (state == DeclarationState::Failed && current == DeclarationState::Failed)) {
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
                      state == DeclarationState::Failed);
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
  if (auto found = derivations_.find(id); found != derivations_.end()) {
    auto expected = derivePersistentId(found->second);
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

std::optional<PersistentDeclarationId> DeclarationRegistry::derivePersistentId(
    const Derivation& recipe) const {
  auto origin = getPersistentId(recipe.origin);
  if (!origin) {
    return {};
  }
  if (recipe.enclosing) {
    const auto& enclosing = getPersistentId(recipe.enclosing);
    if (!enclosing) {
      return {};
    }
    origin = PersistentDeclarationId::inInstance(*origin, *enclosing);
  }
  if (!recipe.specialization) {
    return recipe.role.empty()
               ? origin
               : std::optional{PersistentDeclarationId::generated(
                     *origin, recipe.role, recipe.slot)};
  }
  std::vector<PersistentTypeId> arguments;
  std::optional<std::vector<PersistentTypeId>> variadic;
  if (recipe.variadic) {
    variadic.emplace();
  }
  for (const auto& arg : recipe.arguments) {
    auto key = resolveTypeIdentity(arg);
    if (!key) {
      return {};
    }
    arguments.push_back(*key);
  }
  if (recipe.variadic) {
    for (const auto& arg : *recipe.variadic) {
      auto key = resolveTypeIdentity(arg);
      if (!key) {
        return {};
      }
      variadic->push_back(*key);
    }
  }
  return PersistentDeclarationId::specialization(*origin, arguments, variadic);
}

DeclarationId DeclarationRegistry::registerIdentityDerivation(
    DeclarationId id, Derivation recipe) {
  reserveDeclarationId(id);
  auto key = derivePersistentId(recipe);
  const auto& assignedPersistentId = getPersistentId(id);
  if (assignedPersistentId && (!key || assignedPersistentId != key)) {
    support::logAndThrowError(
        "Registered declaration key disagrees with its derivation");
  }
  if (auto previous = derivations_.find(id); previous != derivations_.end()) {
    if (previous->second != recipe && (!key || assignedPersistentId != key)) {
      support::logAndThrowError("Declaration identity derivation changed");
    }
    return id;
  }
  if (key) {
    if (auto existing = findDeclarationByPersistentId(*key);
        existing && existing != id) {
      return registerIdentityDerivation(existing, std::move(recipe));
    }
  }
  std::set<DeclarationId> inputs{recipe.origin};
  if (recipe.enclosing) {
    inputs.insert(recipe.enclosing);
  }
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
  for (const auto& arg : recipe.arguments) {
    collect(collect, arg);
  }
  if (recipe.variadic) {
    for (const auto& arg : *recipe.variadic) {
      collect(collect, arg);
    }
  }
  for (auto input : inputs) {
    getPersistentId(input);
    dependents_[input].insert(id);
  }
  derivations_.emplace(id, std::move(recipe));
  if (key) {
    assignPersistentId(id, *key);
    propagatePersistentIds(id);
  }
  return id;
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
      if (auto key = derivePersistentId(derivations_.at(dependent))) {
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
  return registerIdentityDerivation(id, {true,
                                         origin,
                                         enclosing,
                                         std::move(arguments),
                                         std::move(variadic),
                                         {},
                                         0});
}

DeclarationId DeclarationRegistry::registerGeneratedDeclaration(
    DeclarationId id, DeclarationId origin, DeclarationId owner,
    const std::string& role, uint64_t slot) {
  return registerIdentityDerivation(id,
                                    {false, origin, owner, {}, {}, role, slot});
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
    sourceDeclarations_[existingDeclarationId].kind = kind;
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
    DeclarationId declarationId,
    const program::DeclarationRecord& importedRecord) {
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
  entries_[declarationPosition].reservedPersistentId.reset();
}

void DeclarationRegistry::validateImportedDeclarationRecord(
    DeclarationId declarationId,
    const program::DeclarationRecord& importedRecord) const {
  const auto& storedRecord = getDeclarationRecord(declarationId);
  const bool hasMatchingNameAndKind =
      storedRecord.getKind() == importedRecord.getKind() &&
      storedRecord.name == importedRecord.name;
  const bool hasMatchingOwnership =
      storedRecord.owner == importedRecord.owner &&
      storedRecord.module == importedRecord.module &&
      storedRecord.bundleHash == importedRecord.bundleHash;
  const bool isOriginalDeclaration =
      !getSourceDeclaration(declarationId).specialization &&
      !getSourceDeclaration(declarationId).origin;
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

std::unique_ptr<program::DeclarationRecord> DeclarationRegistry::createRecord(
    DeclarationKind kind) {
  switch (kind) {
    case DeclarationKind::Module:
      return std::make_unique<program::ModuleDeclarationRecord>();
    case DeclarationKind::Function:
      return std::make_unique<program::FunctionDeclarationRecord>();
    case DeclarationKind::Lambda:
      return std::make_unique<program::LambdaDeclarationRecord>();
    case DeclarationKind::Class:
      return std::make_unique<program::ClassDeclarationRecord>();
    case DeclarationKind::Interface:
      return std::make_unique<program::InterfaceDeclarationRecord>();
    case DeclarationKind::Enum:
      return std::make_unique<program::EnumDeclarationRecord>();
    case DeclarationKind::Variable:
      return std::make_unique<program::VariableDeclarationRecord>();
    case DeclarationKind::Reference:
      return std::make_unique<program::ReferenceDeclarationRecord>();
    case DeclarationKind::Parameter:
      return std::make_unique<program::ParameterDeclarationRecord>();
    case DeclarationKind::TypeParameter:
      return std::make_unique<program::TypeParameterDeclarationRecord>();
    case DeclarationKind::LifetimeParameter:
      return std::make_unique<program::LifetimeParameterDeclarationRecord>();
    case DeclarationKind::Field:
      return std::make_unique<program::FieldDeclarationRecord>();
    case DeclarationKind::Variant:
      return std::make_unique<program::VariantDeclarationRecord>();
    case DeclarationKind::Binding:
      return std::make_unique<program::BindingDeclarationRecord>();
    case DeclarationKind::Alias:
      return std::make_unique<program::AliasDeclarationRecord>();
  }
  logAndThrowError("Unknown declaration kind");
}

DeclarationId DeclarationRegistry::registerDeclaration(
    DeclarationKind kind, std::string name, DeclarationId owner,
    DeclarationId module,
    std::shared_ptr<const SpecializationKey> specialization,
    DeclarationId origin, std::string generatedRole, uint64_t generatedSlot) {
  for (auto dependency : {owner, module, origin}) {
    if (dependency) {
      getDeclarationRecord(dependency);
    }
  }
  std::optional<GeneratedIdentity> generated;
  if (!specialization && origin && owner) {
    generated.emplace(origin, owner, generatedRole, generatedSlot);
    if (auto existing = generatedDeclarations_.find(*generated);
        existing != generatedDeclarations_.end()) {
      const auto& record = getDeclarationRecord(existing->second);
      if (getSourceKind(existing->second) != kind || record.name != name ||
          record.module != module) {
        logAndThrowError("Conflicting generated declaration identity");
      }
      return existing->second;
    }
  }
  auto id = allocateDeclarationId();
  auto record = createRecord(
      kind == DeclarationKind::Reference ? DeclarationKind::Variable : kind);
  record->name = std::move(name);
  record->owner = owner;
  record->module = module;
  if (origin) {
    auto& source = sourceDeclarations_[id];
    source.origin = origin;
    source.generatedRole = std::move(generatedRole);
    source.generatedSlot = generatedSlot;
  }
  entries_[getDeclarationPosition(id)].declaration = std::move(record);
  if (kind == DeclarationKind::Reference) {
    sourceDeclarations_[id].kind = kind;
  }
  if (specialization) {
    sourceDeclarations_[id].specialization = std::move(specialization);
  }
  id = initializePersistentId(id);
  if (generated) {
    generatedDeclarations_.emplace(std::move(*generated), id);
  }
  return id;
}

void DeclarationRegistry::defineDeclaration(
    DeclarationId id, const program::DeclarationRecord& record) {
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
    if (entry.declaration->getKind() == DeclarationKind::Variable &&
        record.getKind() == DeclarationKind::Binding &&
        entry.state == DeclarationState::Registered) {
      // Catch parameters use variable syntax. Once their semantic role is
      // known, replace the unfinished storage record with a binding record.
      // Keep the original role for existing library identity metadata.
      sourceDeclarations_[id].kind = getSourceKind(id);
      entry.declaration = createRecord(DeclarationKind::Binding);
    }
    if (entry.declaration->getKind() != record.getKind()) {
      logAndThrowError(
          "Definition changed the registered declaration kind for " +
          entry.declaration->name + " (" +
          std::to_string(static_cast<int>(entry.declaration->getKind())) +
          " to " + std::to_string(static_cast<int>(record.getKind())) + ")");
    }

    switch (record.getKind()) {
      case DeclarationKind::Module:
        static_cast<program::ModuleDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::ModuleDeclarationRecord&>(record);
        break;
      case DeclarationKind::Function:
        static_cast<program::FunctionDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::FunctionDeclarationRecord&>(record);
        break;
      case DeclarationKind::Lambda:
        static_cast<program::LambdaDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::LambdaDeclarationRecord&>(record);
        break;
      case DeclarationKind::Class: {
        auto& target =
            static_cast<program::ClassDeclarationRecord&>(*entry.declaration);
        auto frontend = std::move(target.frontend);
        target = static_cast<const program::ClassDeclarationRecord&>(record);
        target.frontend = std::move(frontend);
        break;
      }
      case DeclarationKind::Interface: {
        auto& target = static_cast<program::InterfaceDeclarationRecord&>(
            *entry.declaration);
        auto frontend = std::move(target.frontend);
        target =
            static_cast<const program::InterfaceDeclarationRecord&>(record);
        target.frontend = std::move(frontend);
        break;
      }
      case DeclarationKind::Enum: {
        auto& target =
            static_cast<program::EnumDeclarationRecord&>(*entry.declaration);
        auto frontend = std::move(target.frontend);
        target = static_cast<const program::EnumDeclarationRecord&>(record);
        target.frontend = std::move(frontend);
        break;
      }
      case DeclarationKind::Variable:
        static_cast<program::VariableDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::VariableDeclarationRecord&>(record);
        break;
      case DeclarationKind::Reference:
        static_cast<program::ReferenceDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::ReferenceDeclarationRecord&>(record);
        break;
      case DeclarationKind::Parameter:
        static_cast<program::ParameterDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::ParameterDeclarationRecord&>(record);
        break;
      case DeclarationKind::TypeParameter:
        static_cast<program::TypeParameterDeclarationRecord&>(
            *entry.declaration) =
            static_cast<const program::TypeParameterDeclarationRecord&>(record);
        break;
      case DeclarationKind::LifetimeParameter:
        static_cast<program::LifetimeParameterDeclarationRecord&>(
            *entry.declaration) =
            static_cast<const program::LifetimeParameterDeclarationRecord&>(
                record);
        break;
      case DeclarationKind::Field:
        static_cast<program::FieldDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::FieldDeclarationRecord&>(record);
        break;
      case DeclarationKind::Variant:
        static_cast<program::VariantDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::VariantDeclarationRecord&>(record);
        break;
      case DeclarationKind::Binding:
        static_cast<program::BindingDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::BindingDeclarationRecord&>(record);
        break;
      case DeclarationKind::Alias:
        static_cast<program::AliasDeclarationRecord&>(*entry.declaration) =
            static_cast<const program::AliasDeclarationRecord&>(record);
        break;
    }
  }
  entry.declaration->persistentId = key;
  if (entry.declaration->bundleHash.empty()) {
    entry.declaration->bundleHash = bundleHash;
  }
  entry.reservedPersistentId.reset();
  entry.state = DeclarationState::Defined;
}

ClassShapePreparationState DeclarationRegistry::getClassShapePreparationState(
    DeclarationId id) const {
  const auto& construction = getSourceDeclaration(id).classConstruction;
  return construction ? construction->shapeState
                      : ClassShapePreparationState::Unprepared;
}

bool DeclarationRegistry::isClassShapePrepared(DeclarationId id) const {
  const auto state = getClassShapePreparationState(id);
  if (state == ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape preparation re-entered before completion");
  }
  if (state == ClassShapePreparationState::Failed) {
    logAndThrowError("Class shape preparation previously failed");
  }
  return state == ClassShapePreparationState::Ready;
}

bool DeclarationRegistry::beginClassShapePreparation(DeclarationId id) {
  if (getDeclarationRecord(id).getKind() != program::DeclarationKind::Class) {
    logAndThrowError("Class shape preparation requires a class declaration");
  }
  if (isClassShapePrepared(id)) {
    return false;
  }
  auto construction = std::make_unique<ClassConstructionData>();
  construction->shapeState = ClassShapePreparationState::Preparing;
  sourceDeclarations_[id].classConstruction = std::move(construction);
  return true;
}

void DeclarationRegistry::completeClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape completed without active preparation");
  }
  sourceDeclarations_.at(id).classConstruction->shapeState =
      ClassShapePreparationState::Ready;
}

void DeclarationRegistry::failClassShapePreparation(DeclarationId id) {
  if (getClassShapePreparationState(id) !=
      ClassShapePreparationState::Preparing) {
    logAndThrowError("Class shape failed without active preparation");
  }
  sourceDeclarations_.at(id).classConstruction->shapeState =
      ClassShapePreparationState::Failed;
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

}  // namespace sun::semantic_analysis
