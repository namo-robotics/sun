/** @file IterateNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/iteration_protocol.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A structured for-in loop with selected protocol and payload binding. */
struct IterateNode final : SemanticNode {
  SemanticNodeId iterable;
  SemanticNodeId body;
  DeclarationId binding;
  IterationProtocol protocol;

  /** Retain the evaluated iterable, loop scope and resolved protocol. */
  IterateNode(TypeId type, ValueCategory category, SourceOrigin origin,
              SemanticNodeId iterable, SemanticNodeId body,
              DeclarationId binding, IterationProtocol protocol)
      : SemanticNode(SemanticNodeKind::Iterate, type, category,
                     std::move(origin)),
        iterable(iterable),
        body(body),
        binding(binding),
        protocol(protocol) {}

  /** Make a detached copy of this loop and its protocol. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Visit the iterable before the body, excluding selected declarations. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
