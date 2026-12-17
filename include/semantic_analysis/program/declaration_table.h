/** @file Read-only DeclarationTable storage owned by a semantic program. */
#pragma once

#include <memory>
#include <unordered_map>
#include <vector>

#include "semantic_analysis/program/declaration.h"
#include "semantic_analysis/program/program_id.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns semantic records under shared declaration identities. */
class DeclarationTable {
  friend class SemanticProgram;
  friend class SemanticProgramBuilder;
  friend class SemanticSnapshot;
  std::vector<std::unique_ptr<DeclarationRecord>> records_;
  std::vector<DeclarationId> ids_;
  std::unordered_map<DeclarationId, size_t> positions_;

  /** Create an empty table whose identities are independent of storage order.
   */
  DeclarationTable() = default;

  /** Resolve a shared identity to private storage, rejecting foreign IDs. */
  size_t position(DeclarationId id) const {
    auto found = positions_.find(id);
    if (found == positions_.end()) {
      support::logAndThrowError(
          "Semantic identity does not belong to this program");
    }
    return found->second;
  }

 public:
  /** Prevent duplicating program-owned storage. */
  DeclarationTable(const DeclarationTable&) = delete;
  /** Prevent replacing program-owned storage. */
  DeclarationTable& operator=(const DeclarationTable&) = delete;

  /** Read a record by its local ID, validating program ownership and table
   * bounds.
   */
  const DeclarationRecord& get(DeclarationId id) const {
    const auto& record = records_[position(id)];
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

  /** Return declaration IDs in their original allocation order. */
  const std::vector<DeclarationId>& ids() const { return ids_; }

  /** Report whether this program has reserved the supplied declaration. */
  bool contains(DeclarationId id) const { return positions_.contains(id); }

  /** Report how many records this storage contains. */
  size_t size() const { return records_.size(); }
};

}  // namespace sun::semantic_analysis::program
