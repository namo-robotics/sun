/** @file Orders indexed graphs without depending on compiler declarations. */
#pragma once

#include <cstddef>
#include <optional>
#include <vector>

/** Provides utilities shared by compiler subsystems. */
namespace sun::support {

/** Order nodes after their dependencies using a deterministic ready queue.
 * For example, {{1}, {}} produces {1, 0}. Duplicate edges are supported.
 * Initially ready nodes are queued by index; newly ready nodes follow in
 * discovery order. The input is not modified.
 * @param dependencies Dependency indices for each node. Each index must be
 * less than dependencies.size(); an invalid index throws std::out_of_range.
 * @return All node indices in dependency order, or std::nullopt for a cycle.
 * An empty graph returns an empty order. Time and space are O(nodes + edges).
 */
inline std::optional<std::vector<size_t>> topologicalSort(
    const std::vector<std::vector<size_t>>& dependencies) {
  std::vector<size_t> pending(dependencies.size());
  std::vector<std::vector<size_t>> dependents(dependencies.size());
  std::vector<size_t> order;
  order.reserve(dependencies.size());
  for (size_t node = 0; node < dependencies.size(); ++node) {
    pending[node] = dependencies[node].size();
    for (const auto dependency : dependencies[node]) {
      dependents.at(dependency).push_back(node);
    }
    if (!pending[node]) {
      order.push_back(node);
    }
  }
  for (size_t next = 0; next < order.size(); ++next) {
    for (const auto dependent : dependents[order[next]]) {
      if (--pending[dependent] == 0) {
        order.push_back(dependent);
      }
    }
  }
  if (order.size() != dependencies.size()) {
    return std::nullopt;
  }
  return order;
}

}  // namespace sun::support
