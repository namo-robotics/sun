/** @file Read-only semantic information retained after an analysis error. */
#pragma once

#include <memory>
#include <vector>

#include "semantic_analysis/program/semantic_program.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Distinguishes unfinished work from completed and explicitly failed records.
 */
enum class RecordState { Reserved, Complete, Failed };

/** Retains completed records from an interrupted analysis for editor queries.
 * For example, a local declared before an invalid expression still has a type.
 * References can lead to unfinished records, so every lookup is optional.
 * This object cannot transfer its storage to the borrow checker or backend.
 */
class SemanticSnapshot {
  friend class SemanticProgramBuilder;
  std::unique_ptr<const SemanticProgram> program_;
  std::vector<RecordState> nodes_, types_, declarations_;

  /** Take ownership of interrupted construction without publishing it. */
  SemanticSnapshot(std::unique_ptr<const SemanticProgram> program,
                   std::vector<RecordState> nodes,
                   std::vector<RecordState> types,
                   std::vector<RecordState> declarations)
      : program_(std::move(program)),
        nodes_(std::move(nodes)),
        types_(std::move(types)),
        declarations_(std::move(declarations)) {}

 public:
  /** Read an owned source range using the same identity checks as publication.
   */
  const SourceSpan& source(SyntaxId id) const { return program_->source(id); }

  /** Read source results selected before analysis stopped. */
  const std::vector<SourceValue>& sourceValues() const {
    return program_->sourceValues();
  }

  /** Read a completed operation, or null for an absent or unfinished record. */
  const SemanticNode* node(SemanticNodeId id) const;
  /** Read a completed type, or null for an absent or unfinished record. */
  const TypeRecord* type(TypeId id) const;
  /** Read a completed declaration, or null for an absent or unfinished record.
   */
  const DeclarationRecord* declaration(DeclarationId id) const;
  /** Enumerate only completed operations, preserving construction order. */
  std::vector<SemanticNodeId> nodes() const;
  /** Enumerate only completed declarations, preserving construction order. */
  std::vector<DeclarationId> declarations() const;
};

}  // namespace sun::semantic_analysis::program
