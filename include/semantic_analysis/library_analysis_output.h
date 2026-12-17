/** @file Separate semantic and retained syntax outputs for library compilation.
 */
#pragma once

#include <memory>
#include <vector>

#include "moon.pb.h"
#include "semantic_analysis/program/semantic_program.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/** Owns executable semantic records and prepared library syntax metadata.
 * For example, a generic body remains in metadata while concrete bodies live
 * in the semantic program. Neither output retains the analyzer or its scopes.
 */
struct LibraryAnalysisOutput {
  std::unique_ptr<const program::SemanticProgram> program;
  std::vector<sun::moon::ModuleMetadata> syntaxMetadata;
};
}  // namespace sun::semantic_analysis
