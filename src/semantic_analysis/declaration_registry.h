#pragma once

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "ast/source_declaration.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declarations/records/declaration_record.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/visibility.h"
#include "support/error.h"

/** Defines syntax-tree nodes and the annotations used to analyze them. */
namespace sun::ast {
class ExprAST;
}

/** Owns published semantic data and its construction boundary. */
namespace sun::semantic_analysis::program {
class SemanticUnit;
class SemanticUnitBuilder;
class SemanticSnapshot;
}  // namespace sun::semantic_analysis::program

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
using sun::support::logAndThrowError;
struct ModuleLookupMetadata;
struct VariableInfo;

/** Tracks a declaration from registration through complete semantic definition.
 * For example, a function becomes Declared when its signature is usable and
 * Defining while its body is checked, and Defined when checking completes.
 * Semantic units separately retain the constructed body; analysis readiness
 * never depends on attaching semantic operations.
 * Pending means declaration resolution is queued; Resolving means it is
 * running. These transitions are serial.
 */
enum class DeclarationState {
  Registered,
  Pending,
  Resolving,
  Declared,
  Defining,
  Defined,
  Failed
};

/** Owns declaration records and their local and persistent identities.
 * For example, registering Box<i32> reserves a concrete class record; the
 * semantic unit builder defines its fields before publishing an isolated copy.
 * Frontend construction inputs belong to the owning analysis state.
 */
class DeclarationRegistry {
  friend struct ProgramInterface;
  friend class TypeRegistry;
  friend class DeclarationAnalyzer;
  friend class program::SemanticUnit;
  friend class program::SemanticUnitBuilder;
  friend class program::SemanticSnapshot;

  /** A local ID's concrete record, definition state, and pending artifact key.
   * For example, a reservation can receive its persistent ID before its kind
   * and concrete record are known.
   */
  struct DeclarationEntry {
    /** Owns the concrete record; nominal type views hold only weak references.
     * Absent while only the identity is reserved. */
    std::shared_ptr<DeclarationRecord> declaration;
    /** Reserved metadata is not a completed semantic definition. */
    DeclarationState state = DeclarationState::Registered;
    /** Artifact identity retained only until a concrete record exists. */
    std::optional<PersistentDeclarationId> reservedPersistentId;
    /** Identity inputs retained only until a concrete record is created. */
    std::optional<SpecializationIdentity> pendingSpecializationIdentity;
  };

  /** Declaration storage; appending entries preserves existing references. */
  std::deque<DeclarationEntry> entries_;
  /** Local declaration handles in allocation order. */
  std::vector<DeclarationId> ids_;
  /** Maps each local handle to its position in entries_. */
  std::unordered_map<DeclarationId, size_t> declarationIdToEntryIndex_;
  /** Session-local declaration IDs associated with source syntax. */
  std::unordered_map<ast::SyntaxIdentity, DeclarationId> syntaxBindings_;
  /** Shared token distinguishing this analysis session from other sessions. */
  std::shared_ptr<const int> session_ = std::make_shared<const int>(0);
  /** Module handles by owner and name, reused when a module is reopened. */
  std::map<std::pair<DeclarationId, std::string>, DeclarationId> modules_;
  /** Explicit source-name bindings, separate from declaration reservation.
   * An absent module local ID selects the source root. Candidate order is
   * registration order; frontend callers enforce namespace collision rules.
   */
  std::map<std::pair<DeclarationId, std::string>, std::vector<DeclarationId>>
      moduleBindings_;
  /** Number of declarations present when session preparation finished.
   * Presence closes module registration, including an empty registry. Entries
   * before this allocation position have frozen registration metadata; later
   * entries belong to new construction. Local IDs are not allocation positions.
   */
  std::optional<size_t> preparedDeclarationCount_;
  /** Shared variable lookup information and module visibility, excluded from
   * published units. Source-name bindings live in moduleBindings_. */
  std::map<DeclarationId, std::shared_ptr<ModuleLookupMetadata>>
      moduleLookupMetadata_;
  /** Maps artifact identities to their canonical local declaration handles. */
  std::map<PersistentDeclarationId, DeclarationId> byPersistentId_;
  /** Declarations to revisit when an input declaration receives its identity.
   */
  std::map<DeclarationId, std::set<DeclarationId>> dependents_;
  /** Source globals by qualified name; the first declaration of a name wins. */
  std::unordered_map<QualifiedName, DeclarationId> globals_;
  /** Unqualified global names used to quickly reject unsuccessful lookups. */
  std::unordered_set<std::string> globalBaseNames_;
  /** Direct children in semantic allocation order, built for published units.
   */
  std::unordered_map<DeclarationId, std::vector<DeclarationId>>
      ownedDeclarations_;
  /** Greatest local ID in the published registry, or zero when empty. */
  size_t maximumLocalId_ = 0;

 public:
  /** Read the declaration selected for source syntax, or an absent ID. */
  DeclarationId getDeclarationId(const ast::SourceDeclaration& source) const {
    const auto found = syntaxBindings_.find(source.syntaxIdentity());
    return found == syntaxBindings_.end() ? DeclarationId{} : found->second;
  }

  /** Read the declaration selected for a syntax node or prototype. */
  template <typename Syntax>
  DeclarationId getDeclarationId(const Syntax& syntax) const {
    return getDeclarationId(syntax.sourceDeclaration());
  }

  /** Bind syntax to a declaration owned by this registry; reject foreign IDs.
   */
  void setDeclarationId(const ast::SourceDeclaration& source,
                        DeclarationId id) {
    getDeclarationRecord(id);
    syntaxBindings_.insert_or_assign(source.syntaxIdentity(), id);
  }

  /** Associate a syntax node or prototype with its registered declaration. */
  template <typename Syntax>
  void setDeclarationId(const Syntax& syntax, DeclarationId id) {
    setDeclarationId(syntax.sourceDeclaration(), id);
  }

  /** Read the canonical record selected for source syntax. */
  template <typename Syntax>
  const DeclarationRecord& getSourceDeclaration(const Syntax& syntax) const {
    return getDeclarationRecord(getDeclarationId(syntax));
  }

  /** Read source parameter IDs in spelling order, including a pack binder.
   * For example, f(x, args...) exposes x and args even after pack expansion.
   * @param id Callable declaration, or an absent/noncallable identity.
   * @return Temporary source projection of the record's parameter
   * relationships.
   */
  std::vector<DeclarationId> getSourceParameters(DeclarationId id) const;

  /** Read source parameter IDs for a syntax node or prototype. */
  template <typename Syntax>
  std::vector<DeclarationId> getSourceParameters(const Syntax& syntax) const {
    return getSourceParameters(getDeclarationId(syntax));
  }

  /** Read expanded pack IDs, excluding fixed parameters and the receiver. */
  std::vector<DeclarationId> getVariadicParameters(DeclarationId id) const;

  /** Read expanded pack IDs for a syntax node or prototype. */
  template <typename Syntax>
  std::vector<DeclarationId> getVariadicParameters(const Syntax& syntax) const {
    return getVariadicParameters(getDeclarationId(syntax));
  }

  /** Set ordered type binders before registration metadata is frozen.
   * @param id Generic-capable declaration local ID.
   * @param parameters Type parameter local IDs owned by the declaration.
   */
  void setTypeParameters(DeclarationId id,
                         std::vector<DeclarationId> parameters);

  /** Set ordered lifetime binders before registration metadata is frozen.
   * @param id Generic-capable declaration local ID.
   * @param parameters Lifetime parameter local IDs owned by the declaration.
   */
  void setLifetimeParameters(DeclarationId id,
                             std::vector<DeclarationId> parameters);

  /** Set source and expanded callable parameters during registration.
   * For example, a pack has one source binder and several expanded parameters.
   * @param id Callable declaration local ID.
   * @param parameters Fixed parameters followed by expanded pack elements.
   * @param fixedCount Number of fixed parameters in the supplied list.
   * @param variadic Source pack binder, or absent for a nonvariadic callable.
   */
  void setCallableParameters(DeclarationId id,
                             std::vector<DeclarationId> parameters,
                             size_t fixedCount, DeclarationId variadic = {});

  /** Record whether a class retains generic methods before body analysis.
   * @param id Class declaration local ID.
   * @param hasGenericMethods Whether original or partial methods are generic.
   */
  void setClassHasGenericMethods(DeclarationId id, bool hasGenericMethods);

  /** Validate template marking before a caller inserts a source-name binding.
   * @param id Function declaration local ID; rejects frozen classification
   * changes without modifying the record.
   */
  void validateFunctionTemplateRegistration(DeclarationId id) const;

  /** Mark a function as a template during name registration.
   * @param id Function declaration local ID; identical markings are read-only.
   */
  void markFunctionTemplate(DeclarationId id);

  /** Start an independent registry whose declaration handles cannot be copied.
   */
  DeclarationRegistry() = default;
  /** Disallows copying so the owned state cannot be duplicated. */
  DeclarationRegistry(const DeclarationRegistry&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  DeclarationRegistry& operator=(const DeclarationRegistry&) = delete;
  /** Creates an instance with its default state. */
  DeclarationRegistry(DeclarationRegistry&&) = default;
  /** Transfers the stored state from another instance during move assignment.
   */
  DeclarationRegistry& operator=(DeclarationRegistry&&) = default;

  /** Copy records and identity indexes into independent construction storage.
   * The copy preserves local IDs but owns every mutable declaration record.
   * @return Registry whose record writes cannot affect the analyzed contracts.
   */
  std::unique_ptr<DeclarationRegistry> copyRecords() const;
  /** Identify this session even after a previous table has been destroyed. */
  const std::shared_ptr<const int>& getSessionIdentity() const {
    return session_;
  }

  /** Intern reopened module fragments under their existing module entity. */
  DeclarationId getOrCreateModule(const std::string& name,
                                  DeclarationId owner = {}) {
    auto key = std::make_pair(owner, name);
    auto found = modules_.find(key);
    if (found != modules_.end()) {
      return found->second;
    }
    auto id = registerDeclaration(DeclarationKind::Module, name, owner, owner);
    modules_.emplace(std::move(key), id);
    return id;
  }

  /** Read module lookup metadata without creating storage.
   * @param module Module local ID, or absent for source-root declarations.
   * @return Registry-owned metadata, or empty metadata if none were prepared.
   */
  const ModuleLookupMetadata& getModuleLookupMetadata(
      DeclarationId module) const;

  /** Prepare shared lookup metadata before freezing; existing storage remains
   * reusable.
   * @param module Module local ID, or absent for source-root declarations.
   * @return Stable read-only metadata shared by this module's fragments.
   */
  const ModuleLookupMetadata& prepareModuleLookupMetadata(DeclarationId module);

  /** Register a module variable's source name and lookup metadata together.
   * @param module Owning module local ID, or absent for the source root.
   * @param name Source name to expose.
   * @param info Variable lookup information with its declaration local ID.
   */
  void registerModuleVariable(DeclarationId module, const std::string& name,
                              VariableInfo info);

  /** Update a prepared variable's lookup metadata before freezing.
   * Identical metadata remains reusable after freezing.
   * @param module Owning module local ID, or absent for the source root.
   * @param name Qualified source name of the prepared variable.
   * @param visibility Access rule for the variable.
   * @param isCExtern Whether native code owns the variable's storage.
   * @param declaration Variable declaration local ID.
   */
  void setModuleVariableMetadata(DeclarationId module,
                                 const QualifiedName& name,
                                 Visibility visibility, bool isCExtern,
                                 DeclarationId declaration);

  /** Validate and retain visibility shared by reopened module fragments.
   * Identical visibility remains reusable after freezing.
   * @param module Module declaration local ID.
   * @param visibility Declared access rule.
   * @param location Source location for conflicting declarations.
   */
  void setModuleVisibility(
      DeclarationId module, Visibility visibility,
      std::optional<sun::support::SourceLocation> location = {});

  /** List explicitly bound child modules without exposing lexical scopes.
   * @param module Parent module local ID, or absent for the source root.
   * @return Child module names and their declaration local IDs.
   */
  std::map<std::string, DeclarationId> getChildModules(
      DeclarationId module) const;

  /** Bind an imported module under a different parent or source name.
   * For example, importing outer.inner as mapped keeps inner's declaration
   * identity and owner while making mapped visible in the importing namespace.
   * @param module Namespace receiving the alias, or absent for the source root.
   * @param name Source name used to resolve the imported module.
   * @param target Existing module declaration local ID.
   */
  void registerModuleAlias(DeclarationId module, const std::string& name,
                           DeclarationId target);

  /** Make a direct module member available under a source name.
   * For example, two overloads of app.read share one binding with two local
   * IDs. Repeating an identical registration is a no-op. Callers validate
   * language-level collisions before binding; reservation never adds a name.
   * @param module Owning module local ID, or absent for the source root.
   * @param name Nonempty source name to expose.
   * @param declaration Direct member local ID belonging to this registry.
   * @param previous Optional binding to replace in place, preserving overload
   * order when a definition replaces a forward declaration. Must be bound.
   */
  void registerModuleBinding(DeclarationId module, const std::string& name,
                             DeclarationId declaration,
                             DeclarationId previous = {});

  /** Select module members by source name without requiring ready contracts.
   * For example, a pending class remains discoverable while its layout waits
   * for a constant. This performs no visibility check or overload resolution.
   * @param module Module local ID, or absent for the source root.
   * @param name Source name to find.
   * @return Independent candidate list in registration order; unknown names
   * return an empty list. Invalid module identities are errors.
   */
  std::vector<DeclarationId> lookupModuleBindings(
      DeclarationId module, const std::string& name) const;

  /** Whether a nominal declaration supplies a template of the requested kind.
   * For example, a class with generic methods retains template syntax even
   * without class type parameters. An absent local ID returns false; foreign
   * local IDs are rejected.
   * @param id Declaration local ID selected by name lookup.
   * @param kind Requested class, interface, or enum category.
   * @return Whether the record describes the requested nominal template.
   */
  bool isNominalTemplate(DeclarationId id, DeclarationKind kind) const;

  /**
   * Records a global variable under its qualified name, so a use that comes
   * before the declaration can find it. Only variables declared in this
   * program's source are recorded: those of a library and of C code have no
   * initializer to analyze.
   */
  void registerGlobal(const QualifiedName& name, DeclarationId id) {
    getDeclarationRecord(id);
    globals_.try_emplace(name, id);
    globalBaseNames_.insert(name.baseName);
  }

  /** Reports whether any registered global has this unqualified name. */
  bool hasGlobalNamed(const std::string& baseName) const {
    return globalBaseNames_.count(baseName) != 0;
  }

  /** The global variable with this qualified name, or an empty id. */
  DeclarationId findGlobal(const QualifiedName& name) const {
    auto found = globals_.find(name);
    return found == globals_.end() ? DeclarationId{} : found->second;
  }

  /** Allocate a local source declaration ID or reuse a generated declaration
   * with the same origin, owner and role, without making it visible in a scope.
   */
  DeclarationId registerDeclaration(
      DeclarationKind kind, std::string name, DeclarationId owner = {},
      DeclarationId module = {},
      std::optional<SpecializationIdentity> specialization = {},
      DeclarationId origin = {}, std::string generatedRole = {},
      uint64_t generatedSlot = 0);
  /** Import an original library declaration, reusing its persistent identity.
   * For example, importing the same function twice returns the same handle.
   * @param key Persistent identity supplied by the library.
   * @param kind Declaration role, such as a function or module.
   * @param name Name within the enclosing scope.
   * @param owner Registered owner, or an absent handle.
   * @param module Registered containing module, or an absent handle.
   * @param bundleHash Owning artifact's content hash, if available.
   * @return The local handle. Conflicting imported records report an error.
   */
  DeclarationId importLibraryDeclaration(const PersistentDeclarationId& key,
                                         DeclarationKind kind,
                                         const std::string& name,
                                         DeclarationId owner,
                                         DeclarationId module,
                                         const std::string& bundleHash = {});
  /** Restore an artifact's ownership graph before registering its syntax. */
  void importLibraryDeclarationRecords(
      const std::vector<LibraryDeclarationRecord>& records);

  /** Attach imported syntax to its previously interned original declaration. */
  DeclarationId resolveImportedSyntaxDeclaration(
      const std::string& encoded, DeclarationKind kind,
      const std::string& name) const {
    auto id = findDeclarationByPersistentId(
        PersistentDeclarationId::fromString(encoded));
    if (!id) {
      logAndThrowError("Imported syntax has no declaration record");
    }
    const auto& record = getDeclarationRecord(id);
    if (isSpecialization(id) || getDeclarationRecord(id).generatedOrigin ||
        getSourceKind(id) != kind ||
        (kind != DeclarationKind::Module && record.name != name)) {
      logAndThrowError("Imported syntax does not match its declaration record");
    }
    return id;
  }

  /** Read a record with a declaration readiness requirement.
   * For example, Declared permits reading a signature while its body is
   * checked. Appending or defining declarations preserves references and record
   * kinds. This serial read does not synchronize publication or freeze mutable
   * records.
   * @param id Declaration local ID owned by this registry.
   * @param requiredState Defaults to Registered, permitting unfinished or
   * failed metadata; Declared requires Declared, Defining, or Defined; Defined
   * requires Defined. Other requirements are rejected. Declared and Defined
   * reject failures.
   * @return Read-only record of the requested kind, valid while the registry
   * lives.
   */
  template <typename Record = DeclarationRecord>
  const Record& getDeclarationRecord(
      DeclarationId id,
      DeclarationState requiredState = DeclarationState::Registered) const {
    const auto& entry = entries_[getDeclarationPosition(id)];
    bool isReady;
    switch (requiredState) {
      case DeclarationState::Registered:
        isReady = true;
        break;
      case DeclarationState::Declared:
        isReady = isDeclarationDeclared(id);
        break;
      case DeclarationState::Defined:
        isReady = entry.state == DeclarationState::Defined;
        break;
      default:
        logAndThrowError("Invalid declaration read state requirement");
    }
    if (!isReady) {
      if (entry.state == DeclarationState::Failed) {
        logAndThrowError("Declaration previously failed");
      }
      logAndThrowError("Declaration does not satisfy the required state");
    }
    if (!entry.declaration) {
      logAndThrowError("Declaration source record is not registered");
    }
    const auto* typed = dynamic_cast<const Record*>(entry.declaration.get());
    if (!typed) {
      logAndThrowError("Unexpected declaration record type");
    }
    return *typed;
  }

  /** Read a prepared declaration, including one whose body is being checked.
   * For example, recursive calls can read their declared signature.
   * @param id Declaration local ID owned by this registry.
   * @return Read-only record; rejects unfinished preparation and failures.
   */
  template <typename Record = DeclarationRecord>
  const Record& getDeclaredRecord(DeclarationId id) const {
    return getDeclarationRecord<Record>(id, DeclarationState::Declared);
  }

  /** Read a completed definition, such as a function ready for code generation.
   * @param id Declaration local ID owned by this registry.
   * @return Read-only record; rejects unfinished definitions and failures.
   */
  template <typename Record = DeclarationRecord>
  const Record& getDefinedRecord(DeclarationId id) const {
    return getDeclarationRecord<Record>(id, DeclarationState::Defined);
  }

  /** Read the source role retained by imports and identity serialization.
   * Reference declarations resolve to variable storage but retain their source
   * role in the existing library format.
   */
  DeclarationKind getSourceKind(DeclarationId id) const {
    const auto& record = getDeclarationRecord(id);
    return record.getSourceKind();
  }

  /** Read a specialization's template identity without frontend arguments.
   * For example, Box<i32> returns the identity of Box before its body exists.
   * @param id Reserved or completed declaration identity.
   * @return Template identity, or an absent identity for an ordinary
   * declaration.
   */
  DeclarationId getSpecializationOrigin(DeclarationId id) const;

  /** Whether identity registration or a published record describes an instance.
   * @param id Reserved or completed declaration identity.
   * @return True when the declaration specializes a template.
   */
  bool isSpecialization(DeclarationId id) const {
    return bool(getSpecializationOrigin(id));
  }

  /** Advance declaration preparation without downgrading a complete definition.
   * For example, resolving an array return type makes a function Declared.
   * @param id Registered declaration local ID.
   * @param state Next preparation state; invalid transitions are diagnosed.
   */
  void setDeclarationState(DeclarationId id, DeclarationState state);

  /** Read the construction state of a reserved local ID. */
  DeclarationState getDeclarationState(DeclarationId id) const {
    return entries_[getDeclarationPosition(id)].state;
  }

  /** Whether resolved declaration information is available for use.
   * For example, a function's signature remains available while its body is
   * being defined. Failed declarations are never considered declared.
   * @param id Registered declaration local ID.
   * @return True for Declared, Defining, or Defined; false otherwise.
   */
  bool isDeclarationDeclared(DeclarationId id) const;

  /** Enumerate selected declarations in allocation order. */
  const std::vector<DeclarationId>& ids() const { return ids_; }

  /** Report membership without implying that a definition exists. */
  bool contains(DeclarationId id) const {
    return declarationIdToEntryIndex_.contains(id);
  }

  /** Count reservations, including unfinished declarations. */
  size_t size() const { return entries_.size(); }

  /** Read direct children in published allocation order; reject foreign owners.
   */
  std::span<const DeclarationId> ownedBy(DeclarationId owner) const {
    if (owner) {
      getDefinedRecord(owner);
    }
    auto found = ownedDeclarations_.find(owner);
    return found == ownedDeclarations_.end()
               ? std::span<const DeclarationId>{}
               : std::span<const DeclarationId>{found->second};
  }

  /** Read a validated allocation position, which is not a declaration ID. */
  size_t allocationPosition(DeclarationId id) const {
    return getDeclarationPosition(id);
  }

  /** Read the greatest published local ID, or zero for an empty registry. */
  size_t maximumLocalId() const { return maximumLocalId_; }

  /** Read an assigned artifact key, or no key for an unbound declaration. */
  const std::optional<PersistentDeclarationId>& getPersistentId(
      DeclarationId id) const;
  /** Read a required artifact key; absent identities are errors. */
  const PersistentDeclarationId& requirePersistentId(DeclarationId id) const;
  /** Derive a linker symbol from a declaration handle and emission role. */
  std::string getLinkerSymbol(DeclarationId id, const std::string& role) const;
  /** Allocate a handle before any persistent identity is available. */
  DeclarationId allocateDeclarationId();
  /** Retain an existing handle without allocating a replacement identity. */
  void reserveDeclarationId(DeclarationId id);
  /** Find the canonical handle for an artifact identity, or an absent ID. */
  DeclarationId findDeclarationByPersistentId(
      const PersistentDeclarationId& key) const;
  /** Intern an imported identity so repeated imports share one handle. */
  DeclarationId importPersistentIdentity(const PersistentDeclarationId& key);
  /** Bind an original key or verify a derived key, then complete waiting keys.
   * For example, assigning a class key completes specializations using it.
   * @param id Registered declaration handle.
   * @param key Nonempty artifact identity; conflicting assignments are errors.
   * @param bundleHash Optional artifact owner; omission preserves existing
   * ownership.
   */
  void bindPersistentId(DeclarationId id, const PersistentDeclarationId& key,
                        const std::string& bundleHash = {});
  /** Assign a source declaration's identity within a content-addressed
   * artifact. */
  void bindSourceIdentity(DeclarationId id, const std::string& artifact,
                          uint64_t ordinal);
  /** Register a specialization using declaration handles and type recipes.
   * For example, Box<i32> waits for Box's artifact identity if necessary.
   * @param id Handle allocated for this instance.
   * @param origin Template declaration.
   * @param enclosing Optional enclosing instance.
   * @param arguments Ordered concrete type arguments.
   * @param variadic Optional concrete parameter pack, preserving empty packs.
   * @return The supplied handle, or a matching imported handle already
   * registered.
   */
  DeclarationId registerSpecialization(
      DeclarationId id, DeclarationId origin, DeclarationId enclosing,
      std::vector<IdentityType> arguments,
      std::optional<std::vector<IdentityType>> variadic = {});
  /** Whether this declaration has inputs for a derived persistent identity. */
  bool hasPersistentIdentityInputs(DeclarationId id) const;

  /** Resolve a structural type recipe without changing declaration identities.
   * For example, a reference to Person combines its key with reference flags.
   * @param type Owned structural identity inputs.
   * @return The encoded type, or no key while a required input is unresolved.
   */
  std::optional<PersistentTypeId> resolveTypeIdentity(
      const IdentityType& type) const;

  /** Return how many declarations this session has allocated. */
  size_t getDeclarationCount() const { return entries_.size(); }

  /** Read declaration identities in allocation order. */
  const std::vector<DeclarationId>& getDeclarationIds() const { return ids_; }

 private:
  /** Whether session preparation has closed existing registration data. */
  bool isRegistrationFrozen() const {
    return preparedDeclarationCount_.has_value();
  }

  /** Reject unfinished prerequisite resolution before any shared data freezes.
   * Registered metadata-only records and unchecked bodies remain permitted.
   */
  void validateDeclarationPreparation() const;

  /** Close module registration and existing declaration registration together.
   * Called only by the session preparation boundary, with exclusive access.
   */
  void freezeRegistration();

  /** Access a registered record while preparing its declaration relationships.
   */
  template <typename Record = DeclarationRecord>
  Record& getMutableDeclarationRecord(DeclarationId id) {
    return const_cast<Record&>(
        std::as_const(*this).getDeclarationRecord<Record>(id));
  }

  /** Reject changes to a declaration's prepared registration metadata. */
  void requireMutableRegistration(DeclarationId id) const;

  /** Validate binder kinds and ownership before changing registration data. */
  void validateParameters(DeclarationId owner,
                          const std::vector<DeclarationId>& parameters,
                          DeclarationKind kind) const;

  /** Create module lookup metadata before freezing, or reuse existing storage.
   */
  ModuleLookupMetadata& prepareMutableModuleLookupMetadata(
      DeclarationId module);

  /** Reject changes to a source name after module bindings are frozen.
   * @param name Source name whose candidate list would change.
   */
  void requireMutableModuleName(const std::string& name) const;

  /** Copy explicit bindings whose module and members exist in this selection.
   * For example, publication omits bindings for unselected generic instances.
   * @param source Session registry supplying the source-visible bindings.
   */
  void retainModuleBindings(const DeclarationRegistry& source);

  /** Reject a foreign or non-module local ID; absent denotes the source root.
   */
  void validateBindingModule(DeclarationId module) const;

  /** Resolve a declaration identity to this table's private storage position.
   */
  size_t getDeclarationPosition(DeclarationId id) const {
    auto found = declarationIdToEntryIndex_.find(id);
    if (found == declarationIdToEntryIndex_.end()) {
      logAndThrowError("Declaration identity does not belong to this analysis");
    }
    return found->second;
  }

  /** Construct the concrete record matching a registered language role. */
  static std::unique_ptr<DeclarationRecord> createRecord(DeclarationKind kind);
  /** Build ownership and local-ID indexes after publication validation. */
  void buildIndexes();
  /** Copy completed contents into canonical session storage before readiness.
   * For example, a callable contract becomes Declared without completing its
   * body. This publication still requires serial access.
   * @param id Reserved declaration local ID.
   * @param record Privately constructed contents to copy into session storage.
   * @param state Readiness to expose after copying the contents.
   */
  void defineDeclaration(DeclarationId id, const DeclarationRecord& record,
                         DeclarationState state = DeclarationState::Defined);
  /** Evaluate identity inputs without inspecting declaration bodies.
   * For example, Box<i32> requires Box's key and the primitive i32 encoding.
   * @param id Declaration whose record or reservation owns the identity inputs.
   * @return The derived key, or no key while an input is unresolved.
   */
  std::optional<PersistentDeclarationId> derivePersistentId(
      DeclarationId id) const;
  /** Calculate a specialization key when its source and argument keys exist.
   * @param identity Structural specialization inputs, independent of semantic
   * types.
   * @return The derived key, or no key while an input is unresolved.
   */
  std::optional<PersistentDeclarationId> deriveSpecializationId(
      const SpecializationIdentity& identity) const;
  /** Read identity inputs from a concrete record or its unfinished reservation.
   */
  const std::optional<SpecializationIdentity>& getSpecializationIdentity(
      DeclarationId id) const;
  /** Index declarations whose persistent identities this declaration needs. */
  void trackPersistentIdentityDependencies(DeclarationId id);
  /** Complete waiting keys when a declaration receives its artifact key.
   * For example, assigning Box's key can complete Box<i32> and its members.
   * @param id Declaration whose key has become available.
   */
  void propagatePersistentIds(DeclarationId id);
  /** Store an artifact key once and reject conflicting ownership.
   * For example, two different declarations cannot own the same artifact key.
   * @param id Declaration receiving the key.
   * @param key Nonempty artifact identity.
   */
  void assignPersistentId(DeclarationId id, const PersistentDeclarationId& key);
  /** Register one validated library record after its dependencies are imported.
   * For example, a method resolves its owner's persistent ID to a local handle.
   * @param record A record with a valid identity and kind whose nonempty owner
   * and module references already exist in this registry.
   */
  void importLibraryDeclarationRecord(const LibraryDeclarationRecord& record);
  /** Attach source metadata to a reserved identity if it has no record yet.
   * For example, an imported module becomes available for later reopening.
   * @param declarationId Existing local handle receiving source metadata.
   * @param importedRecord Original declaration with registered ownership links.
   */
  void restoreImportedDeclarationRecord(
      DeclarationId declarationId, const DeclarationRecord& importedRecord);
  /** Reject an import that disagrees with an existing declaration record.
   * For example, the same persistent identity cannot name two functions.
   * @param declarationId Existing local handle to validate.
   * @param importedRecord Expected original declaration and artifact ownership.
   */
  void validateImportedDeclarationRecord(
      DeclarationId declarationId,
      const DeclarationRecord& importedRecord) const;
  /** Reuse an imported local declaration ID when its persistent ID matches;
   * otherwise track inputs and assign the new record a persistent ID.
   */
  DeclarationId initializePersistentId(
      DeclarationId id,
      const std::optional<SpecializationIdentity>& specialization);
};

}  // namespace sun::semantic_analysis
