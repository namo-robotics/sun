/** @file Owned source locations and semantic instance origins. */
#pragma once

#include <string>

#include "semantic_analysis/program/ids.h"
#include "support/source_location.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Maps an operation or declaration to source and its concrete instance. */
struct SourceOrigin {
  SyntaxId syntax;
  DeclarationId instance;
  std::string generatedRole;
};

/** Records the expression result selected by analysis for one source instance.
 * For example, a variable read retains its type and selected declaration even
 * when code generation later inserts a load or conversion at the same span.
 */
struct SourceValue {
  SourceOrigin origin;
  TypeId type;
  DeclarationId target;
};

}  // namespace sun::semantic_analysis::program
