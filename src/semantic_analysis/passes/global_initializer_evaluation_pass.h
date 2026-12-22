#pragma once
#include "ast/ast_fwd.h"
#include "semantic_analysis/constants/global_init.h"
#include "semantic_analysis/semantic_analysis_state.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
/** Provides the ordered passes for semantic analysis. */
namespace passes {

/** Evaluate global initializers after all source bodies have been checked. */
class GlobalInitializerEvaluationPass {
  SemanticAnalysisState& analysis_;

 public:
  /** Borrow the analysis session's declaration table. */
  explicit GlobalInitializerEvaluationPass(SemanticAnalysisState& analysis)
      : analysis_(analysis) {}

  /** Evaluate global initializers after all source bodies have been checked. */
  void run(const sun::ast::BlockExprAST& block,
           const constants::GlobalInitializationObserver& observer = {}) const;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
