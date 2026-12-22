/** @file CallNode semantic representation. */
#pragma once

#include <cstddef>
#include <optional>

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A resolved call; arguments include explicit conversions in evaluation order.
 * Direct method calls retain the receiver as their first operand, separately
 * described by the signature's receiver type.
 */
struct CallNode final : SemanticNode {
  DeclarationId callee;
  TypeId signature;
  std::vector<SemanticNodeId> arguments;
  std::optional<size_t> interfaceSlot;
  /** Indirect calls evaluate their callable before the arguments. */
  SemanticNodeId callable;
  /** Indexing borrows its receiver; the generated index buffer lasts only
   * through the call. */
  bool usesIndexProtocol = false;
  /** Constructor-helper effects resolved during field initialization analysis.
   */
  std::vector<DeclarationId> initializedFields;

  /** Construct a resolved node with its metadata and named operands. */
  CallNode(TypeId type, ValueCategory category, SourceOrigin origin,
           DeclarationId callee = {}, TypeId signature = {},
           std::vector<SemanticNodeId> arguments = {},
           std::optional<size_t> interfaceSlot = {})
      : SemanticNode(SemanticNodeKind::Call, type, category, std::move(origin)),
        callee(std::move(callee)),
        signature(std::move(signature)),
        arguments(std::move(arguments)),
        interfaceSlot(std::move(interfaceSlot)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
