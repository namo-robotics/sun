/** @file Semantic declaration metadata and records. */
#pragma once

#include <string>
#include <vector>

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owned serialized template syntax and its resolved declaration environment.
 * Syntax bytes use the existing Moon AST serialization, not a new wire format.
 * Executable consumers never decode this builder/export-only payload.
 */
struct TemplateRecord {
  /** Template syntax encoded in the existing Moon AST format. */
  std::string serializedSyntax;
  /** Declarations available when resolving the template. */
  std::vector<DeclarationId> environment;
};

}  // namespace sun::semantic_analysis::program
