/** @file Shared checks for builder reservation state transitions. */
#pragma once
#include <vector>

#include "semantic_analysis/program/semantic_snapshot.h"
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

/** Complete a reservation once; copy inputs so caller aliases cannot mutate it.
 */
template <typename T>
void finish(std::vector<T>& records, std::vector<RecordState>& states,
            size_t index, const T& record) {
  require(states[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  records[index] = record;
  states[index] = RecordState::Complete;
}

/** Preserve failure permanently instead of publishing a partially resolved
 * record. */
inline void markFailed(std::vector<RecordState>& states, size_t index) {
  require(states[index] == RecordState::Reserved,
          "Semantic record is not reserved");
  states[index] = RecordState::Failed;
}

}  // namespace sun::semantic_analysis::program::builder_detail
