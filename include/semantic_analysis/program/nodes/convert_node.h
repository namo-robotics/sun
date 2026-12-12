/** @file ConvertNode semantic representation. */
#pragma once

#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A selected semantic conversion, not a request for overload resolution. */
struct ConvertNode final : SemanticNode {
  SemanticNodeId value;
  ConversionKind conversionKind = ConversionKind::PassValue;

  /** Construct a resolved node with its metadata and named operands. */
  ConvertNode(TypeId type, ValueCategory category, SourceOrigin origin,
              SemanticNodeId value = {},
              ConversionKind conversionKind = ConversionKind::PassValue)
      : SemanticNode(SemanticNodeKind::Convert, type, category,
                     std::move(origin)),
        value(std::move(value)),
        conversionKind(conversionKind) {}

  /** Make a detached copy preserving this node's concrete type. */
  std::unique_ptr<SemanticNode> clone() const override;
  /** Return this node's ordered structural children. */
  std::vector<SemanticNodeId> children() const override;
};

}  // namespace sun::semantic_analysis::program
