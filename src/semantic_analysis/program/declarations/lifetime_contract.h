/** @file Semantic declaration metadata and records. */
#pragma once

#include <vector>

#include "semantic_analysis/program/declarations/lifetime_use.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Lifetime metadata for a type use, including nested callable positions. */
struct LifetimeContract {
  LifetimeUse lifetime;
  std::vector<LifetimeUse> arguments;
  std::vector<LifetimeContract> parameters;
  std::vector<LifetimeContract> results;
};

}  // namespace sun::semantic_analysis::program
