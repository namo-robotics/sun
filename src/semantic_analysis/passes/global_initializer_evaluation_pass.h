#pragma once
#include "ast/ast_fwd.h"
#include "semantic_analysis/constants/global_init.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
class AnalysisContext;

/** Provides the ordered passes for semantic analysis. */
namespace passes {

/** Evaluate global initializers after all source bodies have been checked. */
class GlobalInitializerEvaluationPass {
  AnalysisContext& context_;

 public:
  /** Borrow the requesting context's session and private checking decisions. */
  explicit GlobalInitializerEvaluationPass(AnalysisContext& context)
      : context_(context) {}

  /** Evaluate global initializers after all source bodies have been checked. */
  void run(const sun::ast::BlockExprAST& block,
           const constants::GlobalInitializationObserver& observer = {}) const;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
