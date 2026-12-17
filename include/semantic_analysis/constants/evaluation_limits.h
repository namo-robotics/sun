/** @file Shared bounds for compile-time evaluation across compiler stages. */
#pragma once

#include <cstddef>

/** Evaluates constant expressions while a program is being analyzed. */
namespace sun::semantic_analysis::constants {
/**
 * Most statements and loop turns evaluated for one constant query. A function
 * that never finishes must not hang the compiler; past the limit its value
 * remains unknown and runtime evaluation is retained.
 */
constexpr size_t kMaxEvaluationSteps = 1'000'000;

/** Most function calls in progress at once while evaluating an initializer. */
constexpr size_t kMaxCallDepth = 200;

}  // namespace sun::semantic_analysis::constants
