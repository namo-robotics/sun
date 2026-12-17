/** @file Central declaration identity registration and artifact derivation. */
#include "semantic_analysis/declaration_registry.h"

#include "support/error.h"

/** Resolves declarations and constructs semantic programs. */
namespace sun::semantic_analysis {
const std::optional<PersistentDeclarationId>& DeclarationRegistry::persistentId(
    DeclarationId id) const {
  return entries_[position(id)].persistentId;
}

const PersistentDeclarationId& DeclarationRegistry::requirePersistentId(
    DeclarationId id) const {
  const auto& key = persistentId(id);
  if (!key) {
    support::logAndThrowError("Declaration has no persistent ID");
  }
  return *key;
}

std::string DeclarationRegistry::linkerSymbol(DeclarationId id,
                                              const std::string& role) const {
  return requirePersistentId(id).symbol(role);
}

DeclarationId DeclarationRegistry::create() {
  auto id = createDeclarationId();
  reserve(id);
  return id;
}

void DeclarationRegistry::reserve(DeclarationId id) {
  if (!id) {
    support::logAndThrowError("Cannot register an absent declaration ID");
  }
  if (positions_.contains(id)) {
    return;
  }
  positions_.emplace(id, entries_.size());
  ids_.push_back(id);
  entries_.emplace_back();
}

DeclarationId DeclarationRegistry::findPersistentId(
    const PersistentDeclarationId& key) const {
  const auto found = byPersistentId_.find(key);
  return found == byPersistentId_.end() ? DeclarationId{} : found->second;
}

DeclarationId DeclarationRegistry::importIdentity(
    const PersistentDeclarationId& key) {
  if (auto id = findPersistentId(key)) {
    return id;
  }
  const auto id = create();
  bindPersistentId(id, key);
  return id;
}

void DeclarationRegistry::assign(DeclarationId id,
                                 const PersistentDeclarationId& key) {
  if (key.empty()) {
    support::logAndThrowError("Cannot bind an empty persistent ID");
  }
  reserve(id);
  auto& previous = entries_[position(id)].persistentId;
  if (previous && *previous != key) {
    support::logAndThrowError(
        "Declaration already has another persistent identity");
  }
  if (auto existing = findPersistentId(key); existing && existing != id) {
    support::logAndThrowError(
        "Persistent identity already belongs to another declaration");
  }
  previous = key;
  byPersistentId_.emplace(key, id);
}

void DeclarationRegistry::bindPersistentId(DeclarationId id,
                                           const PersistentDeclarationId& key,
                                           const std::string& bundleHash) {
  reserve(id);
  auto& record = entries_[position(id)].declaration;
  if (record && !bundleHash.empty() && !record->bundleHash.empty() &&
      record->bundleHash != bundleHash) {
    support::logAndThrowError("Declaration already belongs to another bundle");
  }
  if (auto found = derivations_.find(id); found != derivations_.end()) {
    auto expected = derive(found->second);
    if (!expected || *expected != key) {
      support::logAndThrowError(
          "Derived persistent ID must be assigned from its resolved inputs");
    }
  }
  assign(id, key);
  if (record && !bundleHash.empty()) {
    record->bundleHash = bundleHash;
  }
  propagate(id);
}

void DeclarationRegistry::bindSourceIdentity(DeclarationId id,
                                             const std::string& artifact,
                                             uint64_t ordinal) {
  bindPersistentId(id, PersistentDeclarationId::original(artifact, ordinal),
                   artifact);
}

std::optional<PersistentTypeId> DeclarationRegistry::resolve(
    const IdentityType& type) const {
  using Kind = IdentityType::Kind;
  if (type.kind == Kind::Unresolved) {
    return {};
  }
  if (type.kind == Kind::Exact) {
    return type.exact;
  }
  if (type.kind == Kind::Nominal) {
    const auto& key = persistentId(type.declaration);
    return key ? std::optional{PersistentTypeId::nominal(*key)} : std::nullopt;
  }
  std::vector<PersistentTypeId> children;
  for (const auto& child : type.children) {
    auto key = resolve(child);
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

std::optional<PersistentDeclarationId> DeclarationRegistry::derive(
    const Derivation& recipe) const {
  auto origin = persistentId(recipe.origin);
  if (!origin) {
    return {};
  }
  if (recipe.enclosing) {
    const auto& enclosing = persistentId(recipe.enclosing);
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
    auto key = resolve(arg);
    if (!key) {
      return {};
    }
    arguments.push_back(*key);
  }
  if (recipe.variadic) {
    for (const auto& arg : *recipe.variadic) {
      auto key = resolve(arg);
      if (!key) {
        return {};
      }
      variadic->push_back(*key);
    }
  }
  return PersistentDeclarationId::specialization(*origin, arguments, variadic);
}

DeclarationId DeclarationRegistry::define(DeclarationId id, Derivation recipe) {
  reserve(id);
  auto key = derive(recipe);
  if (persistentId(id) && (!key || persistentId(id) != key)) {
    support::logAndThrowError(
        "Registered declaration key disagrees with its derivation");
  }
  if (auto previous = derivations_.find(id); previous != derivations_.end()) {
    if (previous->second != recipe && (!key || persistentId(id) != key)) {
      support::logAndThrowError("Declaration identity derivation changed");
    }
    return id;
  }
  if (key) {
    if (auto existing = findPersistentId(*key); existing && existing != id) {
      return define(existing, std::move(recipe));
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
    persistentId(input);
    dependents_[input].insert(id);
  }
  derivations_.emplace(id, std::move(recipe));
  if (key) {
    assign(id, *key);
    propagate(id);
  }
  return id;
}

void DeclarationRegistry::propagate(DeclarationId id) {
  std::vector<DeclarationId> pending{id};
  while (!pending.empty()) {
    auto ready = pending.back();
    pending.pop_back();
    for (auto dependent : dependents_[ready]) {
      if (persistentId(dependent)) {
        continue;
      }
      if (auto key = derive(derivations_.at(dependent))) {
        assign(dependent, *key);
        pending.push_back(dependent);
      }
    }
  }
}

DeclarationId DeclarationRegistry::specialize(
    DeclarationId id, DeclarationId origin, DeclarationId enclosing,
    std::vector<IdentityType> arguments,
    std::optional<std::vector<IdentityType>> variadic) {
  return define(id, {true,
                     origin,
                     enclosing,
                     std::move(arguments),
                     std::move(variadic),
                     {},
                     0});
}

DeclarationId DeclarationRegistry::generated(DeclarationId id,
                                             DeclarationId origin,
                                             DeclarationId owner,
                                             const std::string& role,
                                             uint64_t slot) {
  return define(id, {false, origin, owner, {}, {}, role, slot});
}

/** Keeps import indexing details local to this translation unit. */
namespace {
/** Stores record positions and validated keys for one import batch. */
struct ImportIndex {
  std::unordered_map<std::string, size_t> keyToIndex;
  std::vector<PersistentDeclarationId> keys;
};

/** Validate imported keys and kinds, and index their record positions. */
ImportIndex indexImportRecords(
    const std::vector<LibraryDeclarationRecord>& records) {
  std::unordered_map<std::string, size_t> keyToIndex;
  keyToIndex.reserve(records.size());
  std::vector<PersistentDeclarationId> keys(records.size());
  for (size_t i = 0; i < records.size(); ++i) {
    keys[i] = PersistentDeclarationId::fromString(records[i].persistentId);
    if (records[i].kind > static_cast<uint32_t>(DeclarationKind::Alias)) {
      logAndThrowError("Imported declaration has an unknown kind");
    }
    keyToIndex.try_emplace(records[i].persistentId, i);
  }
  return {std::move(keyToIndex), std::move(keys)};
}

}  // namespace

void DeclarationRegistry::importLibraryDeclarationRecords(
    const std::vector<LibraryDeclarationRecord>& records) {
  auto [keyToIndex, keys] = indexImportRecords(records);

  // Prepare data structures for tracking pending dependencies and
  // ready-to-process records.
  std::vector<size_t> pending(records.size());
  std::vector<std::vector<size_t>> dependents(records.size());
  std::deque<size_t> ready;
  for (size_t i = 0; i < records.size(); ++i) {
    for (const auto* link : {&records[i].owner, &records[i].module}) {
      if (link->empty()) {
        continue;
      }
      auto found = keyToIndex.find(*link);
      if (found != keyToIndex.end()) {
        ++pending[i];
        dependents[found->second].push_back(i);
      } else if (!findPersistentId(
                     PersistentDeclarationId::fromString(*link))) {
        logAndThrowError("Imported declaration refers to a missing owner");
      }
    }
    if (!pending[i]) {
      ready.push_back(i);
    }
  }

  // Resolve an owner or module key, preserving absent references.
  auto reference = [&](const std::string& key) {
    return key.empty()
               ? DeclarationId{}
               : findPersistentId(PersistentDeclarationId::fromString(key));
  };

  // Process the records in a topological order based on their dependencies.
  size_t restored = 0;
  while (!ready.empty()) {
    const auto i = ready.front();
    ready.pop_front();
    const auto& record = records[i];
    importLibraryDeclaration(keys[i], static_cast<DeclarationKind>(record.kind),
                             record.name, reference(record.owner),
                             reference(record.module), record.bundleHash);
    ++restored;
    for (auto dependent : dependents[i]) {
      if (--pending[dependent] == 0) {
        ready.push_back(dependent);
      }
    }
  }

  if (restored != records.size()) {
    logAndThrowError("Imported declaration ownership contains a cycle");
  }
}

}  // namespace sun::semantic_analysis
