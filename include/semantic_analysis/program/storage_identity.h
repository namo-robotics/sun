/** @file Shared identity checks for the parts of a semantic program. */
#pragma once

#include "semantic_analysis/program/ids.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Allocates and validates IDs for tables sharing one program lifetime. */
class StorageIdentity {
  std::shared_ptr<const int> owner_ = std::make_shared<const int>(0);

 public:
  /** Allocate a local ID; only owning storage exposes the resulting IDs. */
  template <typename Tag>
  Id<Tag> make(size_t index) const {
    return Id<Tag>(owner_, index);
  }

  /** Reject absent, foreign or out-of-range IDs before indexing a table. */
  template <typename Tag>
  size_t checked(Id<Tag> id, size_t size) const {
    if (!id || id.owner_ != owner_ || id.index_ > size) {
      support::logAndThrowError(
          "Semantic identity does not belong to this program");
    }
    return id.index_ - 1;
  }
};

}  // namespace sun::semantic_analysis::program
