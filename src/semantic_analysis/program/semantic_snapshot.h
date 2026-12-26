/** @file Read-only semantic information retained after an analysis error. */
#pragma once

#include <memory>
#include <vector>

#include "semantic_analysis/program/semantic_unit.h"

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
  friend class SemanticUnitBuilder;
  std::unique_ptr<const SemanticUnit> program_;
  std::vector<RecordState> nodes_, types_;

 public:
  /** Read an owned source range using the same identity checks as publication.
   */
  const sun::support::SourceLocation& source(SyntaxId id) const {
    return program_->source(id);
  }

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
  /** Read a completed callable body, or an absent local ID while unfinished.
   * For example, an error in a later function preserves earlier bodies.
   * @param id Callable declaration local ID, or an absent local ID.
   * @return Completed root; foreign or completed non-callable IDs are errors.
   */
  SemanticNodeId getCallableBody(DeclarationId id) const;
  /** Read a completed global initializer after interrupted analysis.
   * For example, an error in a later global preserves earlier checked roots.
   * @param id Variable declaration local ID, or an absent local ID.
   * @return Completed root, or an absent local ID for unfinished work;
   * foreign or completed non-variable local IDs are errors.
   */
  SemanticNodeId getGlobalInitializer(DeclarationId id) const;
  /** Enumerate only completed operations, preserving construction order. */
  std::vector<SemanticNodeId> nodes() const;
  /** Enumerate only completed declarations, preserving construction order. */
  std::vector<DeclarationId> declarations() const;

 private:
  /** Take ownership of interrupted construction without publishing it. */
  SemanticSnapshot(std::unique_ptr<const SemanticUnit> program,
                   std::vector<RecordState> nodes,
                   std::vector<RecordState> types)
      : program_(std::move(program)),
        nodes_(std::move(nodes)),
        types_(std::move(types)) {}
};

}  // namespace sun::semantic_analysis::program
