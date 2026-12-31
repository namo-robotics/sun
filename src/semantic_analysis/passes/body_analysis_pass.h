#pragma once

#include "semantic_analysis/declaration_id.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
class SemanticAnalyzer;
struct ProgramInterface;

/** Provides the ordered passes for semantic analysis. */
namespace passes {

/** Check source bodies after imported bundles have been prepared. */
class BodyAnalysisPass {
  SemanticAnalyzer& analyzer_;

 public:
  /** Borrow the analysis session's analyzer. */
  explicit BodyAnalysisPass(SemanticAnalyzer& analyzer) : analyzer_(analyzer) {}

  /** Check exactly one logical module's direct source fragments.
   * @param interface Prepared source module index and lexical environments.
   * @param module Module local ID; global scope uses the absent local ID.
   */
  void run(const ProgramInterface& interface, DeclarationId module) const;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
