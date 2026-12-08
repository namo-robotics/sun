/** @file Read-only TypeTable storage owned by a semantic program. */
#pragma once

#include <vector>

#include "semantic_analysis/program/storage_identity.h"
#include "semantic_analysis/program/type.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns completed type records under one program identity. */
class TypeTable {
  friend class SemanticProgram;
  friend class SemanticProgramBuilder;
  StorageIdentity identity_;
  std::vector<TypeRecord> records_;

  /** Bind this storage to its containing program. */
  explicit TypeTable(const StorageIdentity& identity) : identity_(identity) {}

 public:
  /** Prevent duplicating program-owned storage. */
  TypeTable(const TypeTable&) = delete;
  /** Prevent replacing program-owned storage. */
  TypeTable& operator=(const TypeTable&) = delete;

  /** Read an existing record after validating its program identity and range.
   */
  const TypeRecord& get(TypeId id) const {
    return records_[identity_.checked(id, records_.size())];
  }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }
};

}  // namespace sun::semantic_analysis::program
