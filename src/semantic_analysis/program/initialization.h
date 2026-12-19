/** @file Ordered runtime initialization records. */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/source.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A compile-time value or runtime initializer in source initialization order.
 */
struct Initialization {
  DeclarationId declaration;
  SemanticNodeId operation;
  std::vector<DeclarationId> dependencies;
  /** Present instead of an operation when evaluation succeeded at compile time.
   */
  std::optional<ConstantEvalResult> constantEvalResult;
  bool isConst = false;
  /** First reason evaluation required startup, with its source origin. */
  std::string startupReason;
  std::optional<SourceOrigin> refusalOrigin;
};

}  // namespace sun::semantic_analysis::program
