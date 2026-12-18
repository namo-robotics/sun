#pragma once

/** Defines syntax-tree nodes and the annotations used to analyze them. */
namespace sun::ast {
class BlockExprAST;
}

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
class SemanticContext;
}

#include <string>
#include <vector>

#include "moon.pb.h"
#include "semantic_analysis/program/semantic_program.h"

/** Builds and loads compiled Moon libraries and their declaration metadata. */
namespace sun::moon_bundling {

/** Prepare owned library syntax and semantic metadata in its definition scopes.
 */
std::vector<moon::ModuleMetadata> prepareLibraryMetadata(
    const sun::ast::BlockExprAST& program,
    sun::semantic_analysis::SemanticContext& context,
    const sun::semantic_analysis::program::SemanticProgram& semantic,
    const std::string& bundleHash);

}  // namespace sun::moon_bundling
