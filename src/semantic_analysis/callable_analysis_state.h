/** @file Intermediate inputs retained while analyzing callable signatures. */
#pragma once
#include <optional>
#include <vector>

#include "semantic_analysis/capture.h"

/** Resolves callable construction without retaining completed signature copies.
 */
namespace sun::semantic_analysis {
/** Inputs retained only until a callable signature has been prepared.
 * For example, a pack's types are known before its generated parameter IDs.
 * SemanticAnalysisState owns these inputs and erases them after preparation.
 */
struct CallableAnalysisState {
  std::optional<std::vector<sun::types::TypePtr>> parameters;
  sun::types::TypePtr result;
  std::optional<std::vector<sun::types::TypePtr>> pack;
  std::vector<Capture> captures;
};

}  // namespace sun::semantic_analysis
