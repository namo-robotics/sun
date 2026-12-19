/** @file LoopExitNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Structured loop exits retain their resolved target loop. */
struct LoopExitNode final : SemanticNode {
  SemanticNodeId loop;
  bool isContinue = false;

  /** Construct a resolved node with its metadata and named operands. */
  LoopExitNode(TypeId type, ValueCategory category, SourceOrigin origin,
               SemanticNodeId loop = {}, bool isContinue = false)
      : SemanticNode(SemanticNodeKind::LoopExit, type, category,
                     std::move(origin)),
        loop(std::move(loop)),
        isContinue(isContinue) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
