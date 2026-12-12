/** @file Read-only DeclarationTable storage owned by a semantic program. */
#pragma once

#include <memory>
#include <vector>

#include "semantic_analysis/program/declaration.h"
#include "semantic_analysis/program/program_id.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns completed declaration records under one program identity. */
class DeclarationTable {
  friend class SemanticProgram;
  friend class SemanticProgramBuilder;
  ProgramId programId_;
  std::vector<std::unique_ptr<DeclarationRecord>> records_;

  /** Bind this storage to its containing program. */
  explicit DeclarationTable(ProgramId programId) : programId_(programId) {}

 public:
  /** Prevent duplicating program-owned storage. */
  DeclarationTable(const DeclarationTable&) = delete;
  /** Prevent replacing program-owned storage. */
  DeclarationTable& operator=(const DeclarationTable&) = delete;

  /** Read a record by its local ID, validating program ownership and table
   * bounds.
   */
  const DeclarationRecord& get(DeclarationId id) const {
    const auto& record = records_[id.checkedIndex(programId_, records_.size())];
    if (!record) {
      support::logAndThrowError("Semantic declaration is incomplete");
    }
    return *record;
  }

  /** Read a concrete record, reporting a mismatched declaration role. */
  template <typename Record>
  const Record& get(DeclarationId id) const {
    const auto* record = dynamic_cast<const Record*>(&get(id));
    if (!record) {
      support::logAndThrowError("Unexpected semantic declaration record type");
    }
    return *record;
  }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }
};

}  // namespace sun::semantic_analysis::program
