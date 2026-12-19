/** @file Validates record references before accessing semantic storage. */
#include "semantic_analysis/program/ids.h"

#include <cstddef>

#include "semantic_analysis/program/program_id.h"
#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

size_t RecordId::checkedIndex(ProgramId programId, size_t size) const {
  if (!*this || programId_ != programId || index_ > size) {
    support::logAndThrowError(
        "Semantic identity does not belong to this program");
  }
  return index_ - 1;
}

}  // namespace sun::semantic_analysis::program
