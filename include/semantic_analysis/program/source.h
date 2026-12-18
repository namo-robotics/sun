/** @file Owned source locations and semantic instance origins. */
#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** An owned source range; offsets are bytes in the named source file. */
struct SourceSpan {
  /** Source path when the originating syntax retained one. */
  std::optional<std::string> file;
  size_t begin = 0;
  size_t end = 0;
  /** One-based source coordinates, or zero when no position is available. */
  unsigned line = 0;
  unsigned column = 0;
};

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
