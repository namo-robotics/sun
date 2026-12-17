/** @file Read-only DeclarationTable storage owned by a semantic program. */
#pragma once

#include <vector>

#include "semantic_analysis/program/declaration.h"
#include "semantic_analysis/program/program_id.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns completed declaration records under one program identity. */
class DeclarationTable {
  friend class SemanticProgram;
  friend class SemanticProgramBuilder;
  ProgramId programId_;
  std::vector<DeclarationRecord> records_;

  /** Bind this storage to its containing program. */
  explicit DeclarationTable(ProgramId programId) : programId_(programId) {}

 public:
  /** Prevent duplicating program-owned storage. */
  DeclarationTable(const DeclarationTable&) = delete;
  /** Prevent replacing program-owned storage. */
  DeclarationTable& operator=(const DeclarationTable&) = delete;

  /** Read an existing record after validating its program identity and range.
   */
  const DeclarationRecord& get(DeclarationId id) const {
    return records_[id.checkedIndex(programId_, records_.size())];
  }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }
};

}  // namespace sun::semantic_analysis::program
