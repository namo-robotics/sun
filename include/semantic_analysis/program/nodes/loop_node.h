/** @file LoopNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A structured loop with explicit condition, body and optional step. */
struct LoopNode final : SemanticNode {
  SemanticNodeId condition;
  SemanticNodeId body;
  SemanticNodeId step;

  /** Construct a resolved node with its metadata and named operands. */
  LoopNode(TypeId type, ValueCategory category, SourceOrigin origin,
           SemanticNodeId condition = {}, SemanticNodeId body = {},
           SemanticNodeId step = {})
      : SemanticNode(SemanticNodeKind::Loop, type, category, std::move(origin)),
        condition(std::move(condition)),
        body(std::move(body)),
        step(std::move(step)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
