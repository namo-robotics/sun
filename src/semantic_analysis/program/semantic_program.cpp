/** @file Source queries over published semantic data. */
#include "semantic_analysis/program/semantic_program.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

std::vector<SemanticNodeId> SemanticProgram::instances(SyntaxId id) const {
  source(id);
  std::vector<SemanticNodeId> result;
  for (size_t i = 0; i < tree_.records_.size(); ++i) {
    if (tree_.records_[i]->origin.syntax == id) {
      result.push_back(SemanticNodeId(programId_, i + 1));
    }
  }
  return result;
}

std::vector<DeclarationId> SemanticProgram::declarationsFor(SyntaxId id) const {
  source(id);
  std::vector<DeclarationId> result;
  for (size_t i = 0; i < declarations_.records_.size(); ++i) {
    for (const auto& origin : declarations_.records_[i]->origins) {
      if (origin.syntax == id) {
        result.push_back(DeclarationId(programId_, i + 1));
        break;
      }
    }
  }
  return result;
}

}  // namespace sun::semantic_analysis::program
