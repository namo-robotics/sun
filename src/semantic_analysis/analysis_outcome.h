/** @file Carries successful analysis output or a diagnostic with partial work.
 */
#pragma once

#include <memory>
#include <optional>
#include <utility>
#include <variant>

#include "support/error.h"

/** Checks source and retains decisions for separate semantic construction. */
namespace sun::semantic_analysis {
class ProgramAnalysisResult;

/** Returns analysis output together with any failure and incomplete work.
 * For example, an editor reads partial results after a body diagnostic, while
 * a compilation caller uses takeResult() to propagate the same diagnostic.
 * On failure, result is empty and partial may be absent if checking never
 * began. Unexpected implementation exceptions still propagate normally.
 */
template <typename Result = std::monostate,
          typename PartialResult = ProgramAnalysisResult>
struct [[nodiscard]] AnalysisOutcome {
  Result result{};
  std::unique_ptr<const PartialResult> partial;
  std::optional<support::SunError> error;

  /** Whether checking completed without a compiler diagnostic. */
  bool hasSucceeded() const { return !error; }

  /** Transfer successful output, or throw the retained compiler diagnostic.
   * For example, command-line compilation can keep its existing error boundary.
   * @return Owned successful output; consumes this outcome.
   */
  Result takeResult() && {
    if (error) {
      throw *error;
    }
    return std::move(result);
  }
};
}  // namespace sun::semantic_analysis
