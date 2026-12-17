/** @file Mutable semantic construction and validated publication. */
#pragma once

#include <memory>
#include <vector>

#include "semantic_analysis/program/semantic_program.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Distinguishes unfinished work from completed and explicitly failed records.
 */
enum class RecordState { Reserved, Complete, Failed };

/** Builds value-owned records, then transfers them to a read-only program.
 * For example, reserve a function and its nominal type before completing
 * either. No API returns mutable storage or accepts shared mutable semantic
 * objects.
 */
class SemanticProgramBuilder {
  std::unique_ptr<SemanticProgram> program_{new SemanticProgram};
  std::vector<RecordState> nodes_, types_, declarations_;
  /** Identity inputs for reservations that do not yet have concrete records. */
  std::vector<DeclarationIdentity> reservedDeclarationIdentities_;
  /** Access identity metadata before or after a concrete record is completed.
   */
  const DeclarationIdentity& getDeclarationIdentity(DeclarationId id) const;
  /** Update identity metadata during construction without exposing mutable
   * storage. */
  DeclarationIdentity& getDeclarationIdentity(DeclarationId id);
  /** A dependent record: declaration/type discriminator and zero-based index.
   */
  using PersistentIdTarget = std::pair<bool, size_t>;
  std::vector<std::vector<PersistentIdTarget>> typeIdDependents_,
      declarationIdDependents_;
  /** Record persistent-ID inputs once a type description becomes available. */
  void trackPersistentIdDependencies(TypeId id);
  /** Record specialization inputs before its recursive body is completed. */
  void trackPersistentIdDependencies(DeclarationId id);
  /** Assign ready persistent IDs and notify dependents without recursive
   * encoding. */
  void resolvePersistentIds(PersistentIdTarget target);
  /** Derive a persistent type ID when all inputs have persistent IDs. */
  std::optional<semantic_analysis::PersistentTypeId> readyPersistentId(
      TypeId id) const;
  /** Derive a persistent instance ID when its origin and arguments have
   * persistent IDs. */
  std::optional<semantic_analysis::PersistentDeclarationId> readyPersistentId(
      DeclarationId id) const;
  /** Reject access after successful publication. */
  SemanticProgram& active() const;
  /** Check every record and edge before transferring ownership. */
  void validate() const;

 public:
  /** Begin an independent semantic program. */
  SemanticProgramBuilder() = default;
  /** Prevent duplicate builders retaining the same program identity. */
  SemanticProgramBuilder(const SemanticProgramBuilder&) = delete;
  /** Prevent duplicate builder ownership. */
  SemanticProgramBuilder& operator=(const SemanticProgramBuilder&) = delete;
  /** Register a prepared source node without taking a mutable AST pointer. */
  SyntaxId addSyntax(const SourceSpan& source);
  /** Allocate a local node ID for an operation with structured back edges. */
  SemanticNodeId reserveNode();
  /** Allocate a local type ID before recursive members are resolved. */
  TypeId reserveType();
  /** Reuse an equal completed type; recursive nominal types use reservations.
   */
  TypeId internType(const TypeRecord& record);
  /** Return a detached completed type description for further analysis. */
  TypeRecord type(TypeId id) const;
  /** Return a detached completed declaration for further analysis. */
  std::unique_ptr<DeclarationRecord> getDeclaration(DeclarationId id) const;
  /** Find an instance by its local declaration ID without allocating another
   * record.
   */
  DeclarationId findSpecialization(const Specialization& key) const;
  /** Reserve or reuse an instance before resolving its recursive body. Failed
   * instances retain their identity and cannot be retried as new records. */
  DeclarationId reserveSpecialization(const Specialization& key);
  /** Allocate a local declaration ID before resolving mutually recursive
   * bodies. */
  DeclarationId reserveDeclaration(
      std::optional<semantic_analysis::PersistentDeclarationId> persistentId =
          {});
  /** Bind an original or imported persistent ID to a local declaration ID.
   */
  void bindPersistentId(
      DeclarationId id,
      const semantic_analysis::PersistentDeclarationId& persistentId);
  /** Read an assigned persistent type ID using its local type ID.
   */
  semantic_analysis::PersistentTypeId persistentId(TypeId id) const;
  /** Read an assigned persistent declaration ID using its local declaration ID.
   */
  semantic_analysis::PersistentDeclarationId persistentId(
      DeclarationId id) const;
  /** Complete a node once, cloning it to exclude retained mutable aliases. */
  void complete(SemanticNodeId id, const SemanticNode& node);
  /** Complete a type once, copying its value-owned description. */
  void complete(TypeId id, const TypeRecord& record);
  /** Complete a declaration once, preserving existing persistent identities. */
  void complete(DeclarationId id, const DeclarationRecord& record);
  /** Mark a reserved operation as failed; it can never be published. */
  void fail(SemanticNodeId id);
  /** Mark a reserved type as failed. */
  void fail(TypeId id);
  /** Mark a reserved declaration as failed. */
  void fail(DeclarationId id);
  /** Read a declaration's construction state for recursive analysis. */
  RecordState state(DeclarationId id) const;
  /** Read a type's construction state for recursive analysis. */
  RecordState state(TypeId id) const;
  /** Read an operation's construction state. */
  RecordState state(SemanticNodeId id) const;
  /** Reuse one logical module while retaining distinct source fragments. */
  DeclarationId module(const std::string& name, DeclarationId owner,
                       const SourceOrigin& fragment);
  /** Append a global initializer in analysis-selected execution order. */
  void addInitialization(const Initialization& initialization);
  /** Validate and consume the builder; failures leave it available for
   * diagnostics. */
  std::unique_ptr<const SemanticProgram> publish();
};

}  // namespace sun::semantic_analysis::program
