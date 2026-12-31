#pragma once

#include "semantic_analysis/analysis_context.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

class SemanticAnalyzer;

/** Check prepared statements and manage function-body scopes.
 */
class BodyAnalyzer {
  AnalysisContext &ctx_;
  SemanticAnalyzer &sema_;

 public:
  /** Borrow the shared context and checking helpers. */
  BodyAnalyzer(AnalysisContext &context, SemanticAnalyzer &analyzer)
      : ctx_(context), sema_(analyzer) {}

  /** Check a prepared block in source order. */
  void analyzeBlock(sun::ast::BlockExprAST &block);
  /** Enter a resolved function's scope and check defaults, parameters, and
   * body. */
  void analyzeFunction(sun::ast::FunctionAST &function);
  /** Bind a lambda's parameters and captures before checking its body. */
  void analyzeLambda(sun::ast::LambdaAST &lambda);
  /** Check a specialized or default method in its prepared definition scope.
   * For example, a method in Box<i32> inherits T = i32 from its class scope.
   * @param method Method whose signature and body are checked.
   * @param classType Class providing the receiver and member context.
   */
  void analyzeMethodBody(sun::ast::FunctionAST &method,
                         std::shared_ptr<sun::types::ClassType> classType);
  /** Checks bounded exception transfer and its declared propagation boundary.
   */
  void analyzeThrow(sun::ast::ThrowAST &statement);
  /** Resolves handler types and checks each handler in a separate local scope.
   */
  void analyzeTryCatch(sun::ast::TryCatchAST &statement);
  /**
   * Control flow
   */
  void analyzeIfExpr(sun::ast::IfExprAST &ifExpr);
  /**
   * Resolves declarations and checks types in this match expression, recording
   * the results on its syntax nodes.
   */
  void analyzeMatchExpr(sun::ast::MatchExprAST &matchExpr,
                        sun::types::TypePtr expectedType);
  /**
   * Resolves declarations and checks types in this for loop, recording the
   * results on its syntax nodes.
   */
  void analyzeForLoop(sun::ast::ForExprAST &forExpr);
  /**
   * Resolves declarations and checks types in this for in loop, recording the
   * results on its syntax nodes.
   */
  void analyzeForInLoop(sun::ast::ForInExprAST &forInExpr);
  /**
   * Resolves declarations and checks types in this unsafe block, recording the
   * results on its syntax nodes.
   */
  void analyzeUnsafeBlock(sun::ast::UnsafeBlockAST &unsafeBlock);
  /**
   * Resolves declarations and checks types in this return expression, recording
   * the results on its syntax nodes.
   */
  void analyzeReturnExpr(sun::ast::ReturnExprAST &returnExpr);
  /**
   * Resolves declarations and checks types in this variable assignment,
   * recording the results on its syntax nodes.
   */
  void analyzeVariableAssignment(sun::ast::VariableAssignmentAST &varAssign);
  /**
   * Resolves declarations and checks types in this compound assignment,
   * recording the results on its syntax nodes.
   */
  void analyzeCompoundAssignment(sun::ast::CompoundAssignmentAST &compound);
  /**
   * Resolves declarations and checks types in this member assignment, recording
   * the results on its syntax nodes.
   */
  void analyzeMemberAssignment(sun::ast::MemberAssignmentAST &memberAssign);
  /**
   * Resolves declarations and checks types in this indexed assignment,
   * recording the results on its syntax nodes.
   */
  void analyzeIndexedAssignment(sun::ast::IndexedAssignmentAST &assignment);
  /** Checks statement nodes and returns false for value expressions. */
  bool tryAnalyzeStatement(sun::ast::ExprAST &expr,
                           sun::types::TypePtr expectedType = nullptr);

 private:
  /** Resolve named assignment storage and check permission to write it.
   * For example, a global is analyzed on demand before checking its constness.
   * @param assignment Write syntax receiving the selected declaration identity.
   * @return Variable metadata, or null when lookup leaves the value unresolved.
   */
  const VariableInfo *resolveVariableAssignmentTarget(
      sun::ast::VariableAssignmentAST &assignment);
  /** Select the value stored through a variable or reference.
   * For example, assigning through ref i32 checks the value against i32.
   * @param variable Resolved target, possibly absent during incomplete
   * analysis.
   * @param location Source location for unsupported interface-view writes.
   * @return Referent type, ordinary variable type, or an absent type.
   */
  sun::types::TypePtr assignmentValueType(
      const VariableInfo *variable,
      const sun::support::SourceLocation &location);
  /** Validate the signature and decide whether its body can be checked now.
   * For example, an extern signature is checked without entering a body scope.
   * @param function Declaration supplying signature and diagnostic location.
   * @return False for extern declarations, imported stubs and unspecialized
   * variadic bodies.
   */
  bool requiresFunctionBodyAnalysis(const sun::ast::FunctionAST &function);
  /** Resolve the return type visible inside a function body.
   * For example, a const method checks returns against a const view.
   * @param function Declaration whose constructor and test restrictions apply.
   * @return Body return type, possibly absent during generic analysis.
   */
  sun::types::TypePtr resolveFunctionBodyReturnType(
      const sun::ast::FunctionAST &function);
  /** Declare this in the current function scope when a class is active. */
  void declareReceiver(const sun::ast::FunctionAST &function);
  /** Enter a parameter environment for a generic body; otherwise do nothing.
   * @param prototype Signature supplying constrained type parameters.
   */
  void enterGenericParameterScope(const sun::ast::PrototypeAST &prototype);
  /** Register callable parameters in declaration order.
   * For example, specialized methods reuse their already substituted types.
   * @param prototype Signature supplying names and declaration identities.
   * @param resolved Optional concrete types; otherwise resolve each annotation.
   */
  void declareParameters(
      const sun::ast::PrototypeAST &prototype,
      const std::vector<sun::types::TypePtr> *resolved = nullptr);
  /** Register captures with their ownership and constness for nested body
   * checks. */
  void declareCaptures(const sun::ast::PrototypeAST &prototype);
  /** Check synthesized field defaults before callable parameters enter scope.
   */
  void analyzeFieldInitializers(const sun::ast::FunctionAST &function);
  /** Check source statements after skipping the previously checked field
   * defaults. */
  void analyzeFunctionStatements(const sun::ast::FunctionAST &function);
  /**
   * Check `mod.name = value`: the target must be a visible, assignable
   * module-level variable, and the value must fit its type. Also records the
   * global's symbol name on the node for codegen.
   */
  void analyzeModuleGlobalAssignment(sun::ast::MemberAssignmentAST &assign,
                                     const sun::types::Type &objectType);
  /**
   * The variable and resolved type of an `_is&lt;T&gt;(var)` condition, so the
   * then-branch can narrow the variable to T; nothing for other conditions.
   */
  std::optional<std::pair<std::string, sun::types::TypePtr>> extractTypeGuard(
      const sun::ast::ExprAST &cond);
};

}  // namespace sun::semantic_analysis
