/** @file Read-only TypeTable storage owned by a semantic unit. */
#pragma once

#include <vector>

#include "semantic_analysis/program/program_id.h"
#include "semantic_analysis/program/type.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns completed type records under one program identity. */
class TypeTable {
  friend class SemanticUnit;
  friend class SemanticUnitBuilder;
  ProgramId programId_;
  std::vector<TypeRecord> records_;
  /** Empty during preparation; publication may exclude unused contract types.
   */
  std::vector<bool> retained_;

 public:
  /** Prevent duplicating program-owned storage. */
  TypeTable(const TypeTable&) = delete;
  /** Prevent replacing program-owned storage. */
  TypeTable& operator=(const TypeTable&) = delete;

  /** Read a record by its local ID, validating program ownership and table
   * bounds.
   */
  const TypeRecord& get(TypeId id) const {
    const auto index = id.checkedIndex(programId_, records_.size());
    if (!retained_.empty() && !retained_[index]) {
      sun::support::logAndThrowError("Type is not part of this semantic unit");
    }
    return records_[index];
  }

  /** Whether a local slot belongs to this published selection. */
  bool contains(TypeId id) const {
    const auto index = id.checkedIndex(programId_, records_.size());
    return retained_.empty() || retained_[index];
  }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }

 private:
  /** Bind this storage to its containing program. */
  explicit TypeTable(ProgramId programId) : programId_(programId) {}
};

}  // namespace sun::semantic_analysis::program
