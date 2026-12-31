/** @file Expression facts owned by one frontend analysis context. */
#pragma once

#include <unordered_map>

#include "ast/expr_ast.h"
#include "types/types.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/** Stores inferred types and checking decisions outside source syntax.
 * For example, a contextual integer literal can acquire an i16 type while its
 * parsed spelling stays unchanged. Names here describe references and calls;
 * DeclarationNames stores declaration names. Syntax identities prevent address
 * reuse from exposing an earlier object's analysis result.
 */
class ExpressionFacts {
  /** Call and access decisions retained while analyzing an expression. */
  struct Facts {
    sun::types::TypePtr type;
    QualifiedName name;
    DeclarationId target;
    std::vector<sun::types::TypePtr> typeArguments;
    sun::types::TypePtr calleeType;
    bool boundMethod = false;
    sun::types::TypePtr returnTarget;
    int64_t variantTag = -1;
    std::vector<int64_t> matchedTags;
  };

  std::unordered_map<ast::SyntaxIdentity, Facts> facts_;

 public:
  /** Read a resolved reference name or its original imported name. */
  const QualifiedName& name(const ast::ExprAST& syntax) const {
    const auto found = facts_.find(syntax.syntaxIdentity());
    if (found != facts_.end() && !found->second.name.empty()) {
      return found->second.name;
    }
    return syntax.getImportedName();
  }

  /** Record a resolved name without changing source spelling or import
   * metadata. */
  void setName(const ast::ExprAST& syntax, QualifiedName name) {
    facts_[syntax.syntaxIdentity()].name = std::move(name);
  }

  /** Report whether analysis or import metadata supplies a reference name. */
  bool hasName(const ast::ExprAST& syntax) const {
    return !name(syntax).empty();
  }

  /** Read the declaration selected for a reference or call. */
  DeclarationId target(const ast::ExprAST& expression) const {
    return facts(expression).target;
  }

  /** Record a selected declaration without annotating source syntax. */
  void setTarget(const ast::ExprAST& expression, DeclarationId target) {
    facts_[expression.syntaxIdentity()].target = target;
  }

  /** Read an expression's type, or null when it has not been resolved. */
  sun::types::TypePtr get(const ast::ExprAST& expression) const {
    return facts(expression).type;
  }

  /** Record the type selected by analysis or contextual literal inference. */
  void setExpressionType(const ast::ExprAST& expression,
                         sun::types::TypePtr type) {
    facts_[expression.syntaxIdentity()].type = std::move(type);
  }

  /** Read concrete type arguments selected for a generic call or member. */
  const std::vector<sun::types::TypePtr>& typeArguments(
      const ast::ExprAST& expression) const {
    return facts(expression).typeArguments;
  }

  /** Retain the concrete generic arguments used by subsequent call checks. */
  void setTypeArguments(const ast::ExprAST& expression,
                        std::vector<sun::types::TypePtr> arguments) {
    facts_[expression.syntaxIdentity()].typeArguments = std::move(arguments);
  }

  /** Report whether analysis supplied explicit or inferred generic arguments.
   */
  bool hasTypeArguments(const ast::ExprAST& expression) const {
    return !typeArguments(expression).empty();
  }

  /** Read the callable signature selected for a generic call. */
  sun::types::TypePtr calleeType(const ast::ExprAST& expression) const {
    return facts(expression).calleeType;
  }

  /** Record the callable signature used for argument and result checking. */
  void setCalleeType(const ast::ExprAST& expression, sun::types::TypePtr type) {
    facts_[expression.syntaxIdentity()].calleeType = std::move(type);
  }

  /** Report whether a member expression creates a bound method closure. */
  bool isBoundMethod(const ast::ExprAST& expression) const {
    return facts(expression).boundMethod;
  }

  /** Record whether a selected method is being used as a closure value. */
  void setBoundMethod(const ast::ExprAST& expression, bool bound) {
    facts_[expression.syntaxIdentity()].boundMethod = bound;
  }

  /** Read the declared type used to convert a returned value. */
  sun::types::TypePtr returnTarget(const ast::ExprAST& expression) const {
    return facts(expression).returnTarget;
  }

  /** Record the declared type used by return ownership checks. */
  void setReturnTarget(const ast::ExprAST& expression,
                       sun::types::TypePtr type) {
    facts_[expression.syntaxIdentity()].returnTarget = std::move(type);
  }

  /** Read the enum tag selected for a match arm, keyed by its body syntax. */
  int64_t variantTag(const ast::ExprAST& body) const {
    return facts(body).variantTag;
  }

  /** Record the enum tag selected for a named variant pattern. */
  void setVariantTag(const ast::ExprAST& body, int64_t tag) {
    facts_[body.syntaxIdentity()].variantTag = tag;
  }

  /** Read the variants accepted by a typed match arm. */
  const std::vector<int64_t>& matchedTags(const ast::ExprAST& body) const {
    return facts(body).matchedTags;
  }

  /** Collect variants accepted by a typed match arm during analysis. */
  std::vector<int64_t>& matchedTags(const ast::ExprAST& body) {
    return facts_[body.syntaxIdentity()].matchedTags;
  }

  /** Forget an expression's facts before explicitly reanalyzing its body. */
  void erase(const ast::ExprAST& expression) {
    facts_.erase(expression.syntaxIdentity());
  }

  /** Clear expression facts throughout a body before reanalyzing it. */
  void clearTree(const ast::ExprAST& expression);

  /** Copy one expression's recorded decisions into independently owned storage.
   * @param expression Syntax whose decisions should be retained.
   * @param destination Facts receiving a copy when the expression was checked.
   */
  void copyExpression(const ast::ExprAST& expression,
                      ExpressionFacts& destination) const {
    const auto found = facts_.find(expression.syntaxIdentity());
    if (found != facts_.end()) {
      destination.facts_.insert_or_assign(found->first, found->second);
    }
  }

  /** Read argument types in their source evaluation order. */
  std::vector<sun::types::TypePtr> arguments(
      const std::vector<std::unique_ptr<ast::ExprAST>>& arguments) const {
    std::vector<sun::types::TypePtr> result;
    result.reserve(arguments.size());
    for (const auto& argument : arguments) {
      result.push_back(get(*argument));
    }
    return result;
  }

 private:
  /** Read recorded facts without allocating for an unanalyzed expression. */
  const Facts& facts(const ast::ExprAST& expression) const {
    static const Facts empty;
    const auto found = facts_.find(expression.syntaxIdentity());
    return found == facts_.end() ? empty : found->second;
  }
};

}  // namespace sun::semantic_analysis
