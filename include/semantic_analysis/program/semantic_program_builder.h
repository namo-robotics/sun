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
  /** Reserve an operation for structured back edges. */
  NodeId reserveNode();
  /** Reserve a language type before recursive members are resolved. */
  TypeId reserveType();
  /** Reuse an equal completed type; recursive nominal types use reservations.
   */
  TypeId internType(const TypeRecord& record);
  /** Return a detached completed type description for further analysis. */
  TypeRecord type(TypeId id) const;
  /** Return a detached completed declaration for further analysis. */
  DeclarationRecord declaration(DeclarationId id) const;
  /** Find a completed instance using canonical type IDs and the existing key
   * fields. */
  DeclarationId findSpecialization(const Specialization& key) const;
  /** Reserve a declaration before resolving mutually recursive bodies. */
  DeclarationId reserveDeclaration();
  /** Complete a node once, cloning it to exclude retained mutable aliases. */
  void complete(NodeId id, const SemanticNode& node);
  /** Complete a type once, copying its value-owned description. */
  void complete(TypeId id, const TypeRecord& record);
  /** Complete a declaration once, preserving existing portable identities. */
  void complete(DeclarationId id, const DeclarationRecord& record);
  /** Mark a reserved operation as failed; it can never be published. */
  void fail(NodeId id);
  /** Mark a reserved type as failed. */
  void fail(TypeId id);
  /** Mark a reserved declaration as failed. */
  void fail(DeclarationId id);
  /** Read a declaration's construction state for recursive analysis. */
  RecordState state(DeclarationId id) const;
  /** Read a type's construction state for recursive analysis. */
  RecordState state(TypeId id) const;
  /** Read an operation's construction state. */
  RecordState state(NodeId id) const;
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
