/** @file Internal helpers for semantic structural traversal. */
#pragma once

#include <initializer_list>
#include <vector>

#include "semantic_analysis/program/ids.h"

/** Shared implementation details for semantic node traversal. */
namespace sun::semantic_analysis::program::detail {

/** Preserve operand order while omitting absent optional child IDs. */
inline std::vector<SemanticNodeId> collectPresentChildren(
    std::initializer_list<SemanticNodeId> children) {
  std::vector<SemanticNodeId> result;
  result.reserve(children.size());
  for (const auto& child : children) {
    if (child) {
      result.push_back(child);
    }
  }
  return result;
}

}  // namespace sun::semantic_analysis::program::detail
