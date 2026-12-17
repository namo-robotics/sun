/** @file PatternBinding semantic representation. */
#pragma once

#include <cstddef>

#include "semantic_analysis/program/source.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A selected payload position; an absent binding discards that position. */
struct PatternBinding {
  DeclarationId declaration;
  size_t payloadIndex = 0;
  TypeId type;
  SourceOrigin origin;
};

}  // namespace sun::semantic_analysis::program
