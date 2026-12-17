/** @file Read-only TypeTable storage owned by a semantic program. */
#pragma once

#include <vector>

#include "semantic_analysis/program/program_id.h"
#include "semantic_analysis/program/type.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns completed type records under one program identity. */
class TypeTable {
  friend class SemanticProgram;
  friend class SemanticProgramBuilder;
  ProgramId programId_;
  std::vector<TypeRecord> records_;

  /** Bind this storage to its containing program. */
  explicit TypeTable(ProgramId programId) : programId_(programId) {}

 public:
  /** Prevent duplicating program-owned storage. */
  TypeTable(const TypeTable&) = delete;
  /** Prevent replacing program-owned storage. */
  TypeTable& operator=(const TypeTable&) = delete;

  /** Read a record by its local ID, validating program ownership and table
   * bounds.
   */
  const TypeRecord& get(TypeId id) const {
    return records_[id.checkedIndex(programId_, records_.size())];
  }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }
};

}  // namespace sun::semantic_analysis::program
