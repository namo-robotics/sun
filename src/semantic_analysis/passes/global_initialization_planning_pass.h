#pragma once

#include <vector>

#include "ast/ast_fwd.h"
#include "semantic_analysis/constants/global_init.h"

/** Resolves declarations and checks the meaning of Sun programs. */
namespace sun::semantic_analysis {
struct ProgramInterface;
class ExpressionFacts;

/** Provides the ordered passes for semantic analysis. */
namespace passes {

/** Validates startup order and records completed initialization results.
 * For example, a runtime initializer cannot directly read a later runtime
 * global. This pass never evaluates expressions or checks bodies.
 */
class GlobalInitializationPlanningPass {
  /** Global declarations in the order their startup operations execute. */
  using GlobalOrder = std::vector<const sun::ast::VariableCreationAST*>;
  const ProgramInterface& analysis_;
  const ExpressionFacts& expressionFacts_;

 public:
  /** Borrow completed results and checked references without mutable state.
   * @param analysis Session owning completed initialization results.
   * @param expressionFacts Checked references used to validate startup reads.
   */
  GlobalInitializationPlanningPass(const ProgramInterface& analysis,
                                   const ExpressionFacts& expressionFacts)
      : analysis_(analysis), expressionFacts_(expressionFacts) {}

  /** Return completed results in validated startup order.
   * @param block Program containing source and imported globals.
   * @return Ordered initialization plan; missing results or invalid reads fail.
   */
  constants::GlobalInitializationPlan run(
      const sun::ast::BlockExprAST& block) const;

 private:
  /** Reject direct reads of runtime globals initialized later in the order.
   * Reads inside called functions are not inspected.
   * @param order Globals in startup order, with completed results.
   */
  void checkStartupOrder(const GlobalOrder& order) const;
};

}  // namespace passes
}  // namespace sun::semantic_analysis
