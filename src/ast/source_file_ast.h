#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ast/block_expr_ast.h"

/** Defines source syntax retained through frontend analysis. */
namespace sun::ast {

/** Owns one file's ordered declarations and module fragments.
 * For example, two files declaring `module app` retain separate syntax nodes
 * while semantic registration gives both fragments the same module local ID.
 * A file introduces an import environment, but no namespace or runtime block.
 */
class SourceFileAST final : public BlockExprAST {
 public:
  /** Take ownership of the statements parsed from one source file. */
  explicit SourceFileAST(std::vector<std::unique_ptr<ExprAST>> statements)
      : BlockExprAST(std::move(statements), BlockKind::Module) {}

  /** Identify the file boundary to syntax and semantic visitors. */
  ASTNodeType getType() const override { return ASTNodeType::SOURCE_FILE; }

  /** Label the retained file boundary in syntax tree dumps. */
  std::string dotLabel() const override { return "Source file"; }
};

}  // namespace sun::ast
