/** @file Prepares library syntax bindings before releasing the analysis
 * session. */
#include <string>

#include "moon_bundling/metadata_extractor.h"
#include "semantic_analysis/library_analysis_output.h"
#include "semantic_analysis/semantic_analyzer.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
LibraryAnalysisOutput SemanticAnalyzer::analyzeLibrary(
    ast::BlockExprAST& block, const std::string& artifactHash) {
  LibraryAnalysisOutput output;
  output.program = analyzeProgram(block, artifactHash);
  output.syntaxMetadata = moon_bundling::prepareLibraryMetadata(
      block, ctx_, *output.program, artifactHash);
  return output;
}
}  // namespace sun::semantic_analysis
