/** @file Ordered runtime initialization records. */
#pragma once

#include <vector>

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** An ordered runtime initializer and the global storage it initializes. */
struct Initialization {
  DeclarationId declaration;
  NodeId operation;
  std::vector<DeclarationId> dependencies;
};

}  // namespace sun::semantic_analysis::program
