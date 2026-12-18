/** @file Allocates declaration identities independently of stage storage. */
#include "semantic_analysis/declaration_id.h"

#include <atomic>
#include <cstdint>
#include <limits>

#include "support/error.h"

/** Resolves declarations and constructs semantic units. */
namespace sun::semantic_analysis {
DeclarationId createDeclarationId() {
  static std::atomic<uint64_t> next{1};
  auto value = next.load(std::memory_order_relaxed);
  for (;;) {
    if (value == std::numeric_limits<uint64_t>::max()) {
      support::logAndThrowError("Declaration identity space exhausted");
    }
    if (next.compare_exchange_weak(value, value + 1,
                                   std::memory_order_relaxed)) {
      return DeclarationId(value);
    }
  }
}
}  // namespace sun::semantic_analysis
