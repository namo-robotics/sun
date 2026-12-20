#pragma once

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "ast/source_declaration.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/declarations/declaration_record.h"
#include "semantic_analysis/qualified_name.h"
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

struct SpecializationKey;

/** Tracks a declaration from registration through complete semantic definition.
 * For example, a function becomes Declared when its signature is usable and
 * Defining while its body is checked, and Defined when that body is attached.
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

/** Frontend progress for a class's fields and explicit method signatures.
 * Ready describes the shape only; conformance and bodies may still be pending.
 * This state belongs to frontend construction data, not a published record. */
enum class ClassShapePreparationState { Unprepared, Preparing, Ready, Failed };

/** Frontend work retained while constructing a class declaration.
 * For example, Preparing detects an unexpected second preparation request
 * before the first finishes. This data is allocated only when class preparation
 * starts.
 */
struct ClassConstructionData {
  /** Progress resolving fields and explicit method signatures. */
  ClassShapePreparationState shapeState =
      ClassShapePreparationState::Unprepared;
};

/** Frontend inputs whose lifetime ends with the analysis session.
 * For example, an instance retains frontend arguments until semantic types
 * have been constructed. These inputs never enter a published record.
 */
struct SourceDeclarationData {
  /** Original declaration used to derive a generated declaration's identity. */
  DeclarationId origin;
  /** Discriminator for a generated declaration's identity recipe. */
  std::string generatedRole;
  /** Slot distinguishing generated declarations with the same role.
   */
  uint64_t generatedSlot = 0;
  /** Original source role when semantic storage uses a different record kind.
   */
  std::optional<DeclarationKind> kind;
  /** Borrowed declaration syntax, when one node represents the declaration. */
  const ast::ExprAST* astNode = nullptr;
  /** Frontend generic arguments used while resolving a specialization. */
  std::shared_ptr<const SpecializationKey> specialization;
  /** Class-only preparation data, absent until a class shape is requested. */
  std::unique_ptr<ClassConstructionData> classConstruction;
};

/** A type identity recipe whose nominal declarations may resolve later.
 * For example, an array of a recursive class refers to the class ID without
 * expanding its fields. Children contain the element, or the callable result
 * followed by its parameters.
 */
struct IdentityType {
  /** Structural identity forms accepted by specialization registration. */
  enum class Kind {
    Unresolved,
    Exact,
    Nominal,
    Reference,
    Pointer,
    StaticPointer,
    Array,
    Function
  };
  Kind kind = Kind::Unresolved;
  std::optional<PersistentTypeId> exact;
  DeclarationId declaration;
  std::vector<IdentityType> children;
  std::vector<uint64_t> dimensions;
  bool isMutable = false;
  bool canThrow = false;
  bool isLambda = false;
  bool hasRefEnvironment = false;
  bool requiresUnsafe = false;
  bool isCVariadic = false;

  /** Compare recipes without requiring their declarations to be resolved. */
  bool operator==(const IdentityType&) const = default;
};

/** Owns declaration records and their local and persistent identities.
 * For example, registering Box<i32> reserves a concrete class record; the
 * semantic unit builder defines its fields before publishing an isolated copy.
 * Frontend-only associations remain in the analysis session's registry.
 */
class DeclarationRegistry {
  friend class TypeRegistry;
  friend class program::SemanticUnit;
  friend class program::SemanticUnitBuilder;
  friend class program::SemanticSnapshot;

 private:
  /** A local ID's concrete record, definition state, and pending artifact key.
   * For example, a reservation can receive its persistent ID before its kind
   * and concrete record are known.
   */
  struct DeclarationEntry {
    /** Owns the concrete record; nominal type views hold only weak references.
     * Absent while only the identity is reserved. */
    std::shared_ptr<program::DeclarationRecord> declaration;
    /** Reserved metadata is not a completed semantic definition. */
    DeclarationState state = DeclarationState::Registered;
    /** Artifact identity retained only until a concrete record exists. */
    std::optional<PersistentDeclarationId> reservedPersistentId;
  };

  /** Inputs for deriving an instance or generated member's artifact key.
   * For example, Box<i32> records Box's handle and the primitive i32 encoding.
   */
  struct Derivation {
    /** Whether the recipe describes a generic specialization. */
    bool specialization = false;
    /** Source declaration whose persistent identity starts the derivation. */
    DeclarationId origin;
    /** Enclosing instance, if the identity depends on a containing declaration.
     */
    DeclarationId enclosing;
    /** Ordered type arguments used to identify a specialization. */
    std::vector<IdentityType> arguments;
    /** Variadic type arguments; an absent pack differs from an empty pack. */
    std::optional<std::vector<IdentityType>> variadic;
    /** Discriminator for a generated declaration's purpose. */
    std::string role;
    /** Slot distinguishing generated declarations with the same role.
     */
    uint64_t slot = 0;
    /** Compare registrations before assigning an artifact key. */
    bool operator==(const Derivation&) const = default;
  };

  /** Identifies generated declarations by origin, owner, role, and slot before
   * their persistent inputs exist. */
  using GeneratedIdentity =
      std::tuple<DeclarationId, DeclarationId, std::string, uint64_t>;

  /** Declaration storage; appending entries preserves existing references. */
  std::deque<DeclarationEntry> entries_;
  /** Local declaration handles in allocation order. */
  std::vector<DeclarationId> ids_;
  /** Maps each local handle to its position in entries_. */
  std::unordered_map<DeclarationId, size_t> declarationIdToEntryIndex_;
  /** Declaration and binder identities associated with source syntax. */
  std::unordered_map<ast::SyntaxIdentity, DeclarationIdentity> syntaxBindings_;
  /** Shared token distinguishing this analysis session from other sessions. */
  std::shared_ptr<const int> session_ = std::make_shared<const int>(0);
  /** Module handles by owner and name, reused when a module is reopened. */
  std::map<std::pair<DeclarationId, std::string>, DeclarationId> modules_;
  /** Maps artifact identities to their canonical local declaration handles. */
  std::map<PersistentDeclarationId, DeclarationId> byPersistentId_;
  /** Recipes for deriving declaration identities from other identities. */
  std::map<DeclarationId, Derivation> derivations_;
  /** Declarations to revisit when an input declaration receives its identity.
   */
  std::map<DeclarationId, std::set<DeclarationId>> dependents_;
  /** Reuses generated handles with matching origin, owner, role, and slot. */
  std::map<GeneratedIdentity, DeclarationId> generatedDeclarations_;
  /** Source globals by qualified name; the first declaration of a name wins. */
  std::unordered_map<QualifiedName, DeclarationId> globals_;
  /** Unqualified global names used to quickly reject unsuccessful lookups. */
  std::unordered_set<std::string> globalBaseNames_;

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
  static std::unique_ptr<program::DeclarationRecord> createRecord(
      DeclarationKind kind);
  /** Build ownership and local-ID indexes after publication validation. */
  void buildIndexes();
  /** Copy a definition into canonical session storage without retaining
   * aliases. */
  void defineDeclaration(DeclarationId id,
                         const program::DeclarationRecord& record);
  /** Retain frontend-only syntax and type inputs separately from records. */
  std::unordered_map<DeclarationId, SourceDeclarationData> sourceDeclarations_;
  /** Direct children in semantic allocation order, built for published units.
   */
  std::unordered_map<DeclarationId, std::vector<DeclarationId>>
      ownedDeclarations_;
  /** Greatest local ID in the published registry, or zero when empty. */
  size_t maximumLocalId_ = 0;

  /** Evaluate identity inputs without inspecting declaration bodies.
   * For example, Box<i32> requires Box's key and the primitive i32 encoding.
   * @param recipe Owned derivation inputs.
   * @return The derived key, or no key while an input is unresolved.
   */
  std::optional<PersistentDeclarationId> derivePersistentId(
      const Derivation& recipe) const;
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
      DeclarationId declarationId,
      const program::DeclarationRecord& importedRecord);
  /** Reject an import that disagrees with an existing declaration record.
   * For example, the same persistent identity cannot name two functions.
   * @param declarationId Existing local handle to validate.
   * @param importedRecord Expected original declaration and artifact ownership.
   */
  void validateImportedDeclarationRecord(
      DeclarationId declarationId,
      const program::DeclarationRecord& importedRecord) const;
  /** Register derivation inputs and reuse an imported identity when possible.
   * For example, regenerating an imported member returns its original handle.
   * @param id Provisional declaration handle.
   * @param recipe Owned inputs used to derive its artifact key.
   * @return The canonical handle, before the caller exposes the provisional ID.
   */
  DeclarationId registerIdentityDerivation(DeclarationId id, Derivation recipe);

  /** Reuse an imported local declaration ID when its persistent ID matches;
   * otherwise track inputs and assign the new record a persistent ID.
   */
  DeclarationId initializePersistentId(DeclarationId id);

 public:
  /** Resolve the local identities assigned to one source declaration. */
  DeclarationIdentity& getDeclarationIdentity(
      const ast::SourceDeclaration& source) {
    auto [found, inserted] =
        syntaxBindings_.try_emplace(source.syntaxIdentity());
    if (inserted) {
      found->second.imported = source.imported;
    }
    return found->second;
  }

  /** Read assigned identities without allocating for untouched syntax. */
  const DeclarationIdentity& getDeclarationIdentity(
      const ast::SourceDeclaration& source) const {
    static const DeclarationIdentity empty;
    const auto found = syntaxBindings_.find(source.syntaxIdentity());
    return found == syntaxBindings_.end() ? empty : found->second;
  }

  /** Access a node's declaration identities in this analysis session. */
  template <typename Syntax>
  DeclarationIdentity& getDeclarationIdentity(const Syntax& syntax) {
    return getDeclarationIdentity(syntax.sourceDeclaration());
  }

  /** Read a node's declaration identities in this analysis session. */
  template <typename Syntax>
  const DeclarationIdentity& getDeclarationIdentity(
      const Syntax& syntax) const {
    return getDeclarationIdentity(syntax.sourceDeclaration());
  }

  /** Read the local declaration selected for a syntax declaration. */
  template <typename Syntax>
  DeclarationId getDeclarationId(const Syntax& syntax) const {
    return getDeclarationIdentity(syntax).id;
  }

  /** Bind a generated syntax declaration to its allocated local identity. */
  template <typename Syntax>
  void setDeclarationId(const Syntax& syntax, DeclarationId id) {
    getDeclarationIdentity(syntax).id = id;
  }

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

  /** Links a declaration to the syntax node that declares it. */
  void bindAstNode(DeclarationId id, const sun::ast::ExprAST* astNode) {
    getDeclarationRecord(id);
    sourceDeclarations_[id].astNode = astNode;
  }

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
      std::shared_ptr<const SpecializationKey> specialization = {},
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
    if (getSourceDeclaration(id).specialization ||
        getSourceDeclaration(id).origin || getSourceKind(id) != kind ||
        (kind != DeclarationKind::Module && record.name != name)) {
      logAndThrowError("Imported syntax does not match its declaration record");
    }
    return id;
  }

  /** Read registered metadata without requiring a semantic definition.
   * Appending declarations preserves references. Defining a catch parameter
   * can refine its variable syntax into a binding record; callers must
   * reacquire references after that definition.
   */
  const program::DeclarationRecord& getDeclarationRecord(
      DeclarationId id) const {
    const auto& record = entries_[getDeclarationPosition(id)].declaration;
    if (!record) {
      logAndThrowError("Declaration source record is not registered");
    }
    return *record;
  }

  /** Read the source role retained by imports and identity serialization.
   * Reference declarations resolve to variable storage but retain their source
   * role in the existing library format.
   */
  DeclarationKind getSourceKind(DeclarationId id) const {
    const auto& source = getSourceDeclaration(id);
    return source.kind.value_or(getDeclarationRecord(id).getKind());
  }

  /** Read frontend-only inputs; published registries have no such inputs. */
  const SourceDeclarationData& getSourceDeclaration(DeclarationId id) const {
    getDeclarationPosition(id);
    static const SourceDeclarationData empty;
    auto found = sourceDeclarations_.find(id);
    return found == sourceDeclarations_.end() ? empty : found->second;
  }

  /** Read a defined record, rejecting reserved or failed declarations. */
  const program::DeclarationRecord& get(DeclarationId id) const {
    const auto& entry = entries_[getDeclarationPosition(id)];
    if (entry.state != DeclarationState::Defined ||
        !entry.declaration) {
      logAndThrowError("Semantic declaration is incomplete");
    }
    return *entry.declaration;
  }

  /** Read a defined record of the expected concrete kind. */
  template <typename Record>
  const Record& get(DeclarationId id) const {
    const auto* record = dynamic_cast<const Record*>(&get(id));
    if (!record) {
      logAndThrowError("Unexpected semantic declaration record type");
    }
    return *record;
  }

  /** Read class shape preparation progress without exposing mutable state. */
  ClassShapePreparationState getClassShapePreparationState(
      DeclarationId id) const;

  /** Whether the class shape is ready for reuse.
   * Active or failed preparation is diagnosed instead of treated as complete.
   */
  bool isClassShapePrepared(DeclarationId id) const;

  /** Begin shape preparation unless it is already complete.
   * For example, a later body pass reuses a ready shape without preparing it
   * again. Re-entry during preparation and retries after failure are diagnosed.
   * @param id Class declaration local ID.
   * @return Whether this caller must prepare the shape; failures are diagnosed.
   */
  bool beginClassShapePreparation(DeclarationId id);
  /** Mark a preparing class's fields and explicit signatures ready. */
  void completeClassShapePreparation(DeclarationId id);
  /** Retain failure when shape preparation exits without completing. */
  void failClassShapePreparation(DeclarationId id);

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
      get(owner);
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
  /** Register a member or generated declaration inside an existing instance.
   * For example, Box<i32>.value uses the original field and Box<i32>
   * identities.
   * @param id Provisional member handle.
   * @param origin Source member declaration.
   * @param owner Concrete containing declaration.
   * @param role Optional discriminator for generated declarations.
   * @param slot Position within that role.
   * @return The supplied handle, or a matching imported declaration handle.
   */
  DeclarationId registerGeneratedDeclaration(DeclarationId id,
                                             DeclarationId origin,
                                             DeclarationId owner,
                                             const std::string& role = {},
                                             uint64_t slot = 0);

  /** Report whether derivation inputs have already been registered. */
  bool hasDerivation(DeclarationId id) const {
    return derivations_.contains(id);
  }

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
};

}  // namespace sun::semantic_analysis
