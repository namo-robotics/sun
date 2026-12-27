/** @file Shared checks for builder reservation state transitions. */
#pragma once
#include <vector>

#include "semantic_analysis/program/record_state.h"
#include "support/error.h"

/** Internal state-transition checks shared by builder operations. */
namespace sun::semantic_analysis::program::builder_detail {
/** Report a broken publication contract through the compiler diagnostic path.
 */
inline void require(bool condition, const char* message) {
  if (!condition) {
    support::logAndThrowError(message);
  }
}

/** Preserve failure permanently instead of publishing a partially resolved
 * record. */
inline void markFailed(std::vector<RecordState>& states, size_t index) {
  require(states[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  states[index] = RecordState::Failed;
}

}  // namespace sun::semantic_analysis::program::builder_detail
