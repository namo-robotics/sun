/** @file Stable identities for syntax objects during frontend analysis. */
#pragma once

#include <atomic>
#include <cstdint>

/** Defines source syntax independently of resolved compiler data. */
namespace sun::ast {

/** Identifies one syntax object; clones receive new identities. */
using SyntaxIdentity = uint64_t;

/** Allocate a process-local syntax identity without retaining semantic state.
 */
inline SyntaxIdentity createSyntaxIdentity() {
  static std::atomic<SyntaxIdentity> next{1};
  return next.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace sun::ast
