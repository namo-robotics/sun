/** @file TryNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/handler.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A protected block and its ordered exception handlers. */
struct TryNode final : SemanticNode {
  SemanticNodeId body;
  std::vector<Handler> handlers;

  /** Construct a resolved node with its metadata and named operands. */
  TryNode(TypeId type, ValueCategory category, SourceOrigin origin,
          SemanticNodeId body = {}, std::vector<Handler> handlers = {})
      : SemanticNode(SemanticNodeKind::Try, type, category, std::move(origin)),
        body(std::move(body)),
        handlers(std::move(handlers)) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
