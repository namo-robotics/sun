/** @file Tests dependency ordering shared by compiler subsystems. */
#include <gtest/gtest.h>

#include <cstddef>
#include <stdexcept>
#include <vector>

#include "support/topological_sort.h"

/** An empty graph succeeds with an empty order. */
TEST(Support_TopologicalSort, EmptyGraph) {
  const auto order = sun::support::topologicalSort({});
  ASSERT_TRUE(order);
  EXPECT_TRUE(order->empty());
}

/** Shared prerequisites precede their users with deterministic queue ordering.
 */
TEST(Support_TopologicalSort, OrdersSharedDependencies) {
  const auto order = sun::support::topologicalSort({{1, 2}, {3}, {3}, {}, {}});
  ASSERT_TRUE(order);
  EXPECT_EQ(*order, (std::vector<size_t>{3, 4, 1, 2, 0}));
}

/** Repeated references to one prerequisite do not prevent completion. */
TEST(Support_TopologicalSort, DuplicateEdges) {
  const auto order = sun::support::topologicalSort({{1, 1}, {}});
  ASSERT_TRUE(order);
  EXPECT_EQ(*order, (std::vector<size_t>{1, 0}));
}

/** A disconnected cycle rejects the graph even when other nodes are ready. */
TEST(Support_TopologicalSort, DisconnectedCycle) {
  EXPECT_FALSE(sun::support::topologicalSort({{}, {2}, {1}}));
}

/** A node cannot depend on itself. */
TEST(Support_TopologicalSort, SelfCycle) {
  EXPECT_FALSE(sun::support::topologicalSort({{0}}));
}

/** Invalid node indices fail instead of accessing storage outside the graph. */
TEST(Support_TopologicalSort, InvalidDependencyIndex) {
  EXPECT_THROW(sun::support::topologicalSort({{1}}), std::out_of_range);
}
