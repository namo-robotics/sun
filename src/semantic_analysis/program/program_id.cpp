/** @file Allocates program identities without reuse or per-program allocations.
 */
#include "semantic_analysis/program/program_id.h"

#include <atomic>
#include <limits>

#include "support/error.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

ProgramId createProgramId() {
  static std::atomic<ProgramId> lastId{0};
  auto previous = lastId.load(std::memory_order_relaxed);
  for (;;) {
    if (previous == std::numeric_limits<ProgramId>::max()) {
      support::logAndThrowError("Semantic program identities are exhausted");
    }
    const auto next = previous + 1;
    // Saturate on exhaustion: fetch_add would wrap and allow IDs to be reused.
    if (lastId.compare_exchange_weak(previous, next,
                                     std::memory_order_relaxed)) {
      return next;
    }
  }
}

}  // namespace sun::semantic_analysis::program
