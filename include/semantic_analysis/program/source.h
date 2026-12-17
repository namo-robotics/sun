/** @file Owned source locations and semantic instance origins. */
#pragma once

#include <cstddef>
#include <string>

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** An owned source range; offsets are bytes in the named source file. */
struct SourceSpan {
  std::string file;
  size_t begin = 0;
  size_t end = 0;
};

/** Maps an operation or declaration to source and its concrete instance. */
struct SourceOrigin {
  SyntaxId syntax;
  DeclarationId instance;
  std::string generatedRole;
};

}  // namespace sun::semantic_analysis::program
