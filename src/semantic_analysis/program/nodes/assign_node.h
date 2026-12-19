/** @file AssignNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Writes a value, distinguishing initialization from replacement.
 * Evaluate storage before the value. Reads of the same storage operation inside
 * the value reuse that address, so an indexed compound update evaluates its
 * index once.
 */
struct AssignNode final : SemanticNode {
  SemanticNodeId storage;
  SemanticNodeId value;
  bool initializes = false;
  /** Optional result aliases the value or an operand beneath its conversions.
   * For example, an indexed store may truncate an i64 to i8 while yielding the
   * original i64. This is a reference into value, not another evaluation.
   */
  SemanticNodeId resultValue;

  /** Construct a resolved node with its metadata and named operands. */
  AssignNode(TypeId type, ValueCategory category, SourceOrigin origin,
             SemanticNodeId storage = {}, SemanticNodeId value = {},
             bool initializes = false, SemanticNodeId resultValue = {})
      : SemanticNode(SemanticNodeKind::Assign, type, category,
                     std::move(origin)),
        storage(std::move(storage)),
        value(std::move(value)),
        initializes(initializes),
        resultValue(std::move(resultValue)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
