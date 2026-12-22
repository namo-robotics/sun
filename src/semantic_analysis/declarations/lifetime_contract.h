/** @file Semantic declaration metadata and records. */
#pragma once

#include <vector>

#include "semantic_analysis/declarations/lifetime_use.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Lifetime metadata for a type use, including nested callable positions. */
struct LifetimeContract {
  LifetimeUse lifetime;
  std::vector<LifetimeUse> arguments;
  std::vector<LifetimeContract> parameters;
  std::vector<LifetimeContract> results;
};

}  // namespace sun::semantic_analysis
