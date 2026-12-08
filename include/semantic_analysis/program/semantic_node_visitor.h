/** @file Read-only visitor dispatch for semantic nodes. */
#pragma once
#include "semantic_analysis/program/semantic_node.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Handles each concrete semantic node without mutating the program. */
class SemanticNodeVisitor {
 public:
  /** Destroy a concrete visitor through its interface. */
  virtual ~SemanticNodeVisitor() = default;
  /** Handle a resolved constant node. */
  virtual void visit(const ConstantNode& node) = 0;
  /** Handle a resolved storage node. */
  virtual void visit(const StorageNode& node) = 0;
  /** Handle a resolved load node. */
  virtual void visit(const LoadNode& node) = 0;
  /** Handle a resolved field node. */
  virtual void visit(const FieldNode& node) = 0;
  /** Handle a resolved index node. */
  virtual void visit(const IndexNode& node) = 0;
  /** Handle a resolved assign node. */
  virtual void visit(const AssignNode& node) = 0;
  /** Handle a resolved convert node. */
  virtual void visit(const ConvertNode& node) = 0;
  /** Handle a resolved call node. */
  virtual void visit(const CallNode& node) = 0;
  /** Handle a resolved construct node. */
  virtual void visit(const ConstructNode& node) = 0;
  /** Handle a resolved closure node. */
  virtual void visit(const ClosureNode& node) = 0;
  /** Handle a resolved block node. */
  virtual void visit(const BlockNode& node) = 0;
  /** Handle a resolved branch node. */
  virtual void visit(const BranchNode& node) = 0;
  /** Handle a resolved loop node. */
  virtual void visit(const LoopNode& node) = 0;
  /** Handle a resolved match node. */
  virtual void visit(const MatchNode& node) = 0;
  /** Handle a resolved unsafe node. */
  virtual void visit(const UnsafeNode& node) = 0;
  /** Handle a resolved return node. */
  virtual void visit(const ReturnNode& node) = 0;
  /** Handle a resolved throw node. */
  virtual void visit(const ThrowNode& node) = 0;
  /** Handle a resolved try node. */
  virtual void visit(const TryNode& node) = 0;
  /** Handle a resolved loop-exit node. */
  virtual void visit(const LoopExitNode& node) = 0;
};

/** Adapters for visitors expressed as generic functions. */
namespace detail {
/** Dispatches every node kind to one callable without allocating storage. */
template <typename Function>
class NodeVisitorAdapter final : public SemanticNodeVisitor {
  const Function& function_;

 public:
  /** Borrow the callable for the duration of a visit. */
  explicit NodeVisitorAdapter(const Function& function) : function_(function) {}

  /** Forward a concrete constant node to the callable. */
  void visit(const ConstantNode& node) override { function_(node); }

  /** Forward a concrete storage node to the callable. */
  void visit(const StorageNode& node) override { function_(node); }

  /** Forward a concrete load node to the callable. */
  void visit(const LoadNode& node) override { function_(node); }

  /** Forward a concrete field node to the callable. */
  void visit(const FieldNode& node) override { function_(node); }

  /** Forward a concrete index node to the callable. */
  void visit(const IndexNode& node) override { function_(node); }

  /** Forward a concrete assign node to the callable. */
  void visit(const AssignNode& node) override { function_(node); }

  /** Forward a concrete convert node to the callable. */
  void visit(const ConvertNode& node) override { function_(node); }

  /** Forward a concrete call node to the callable. */
  void visit(const CallNode& node) override { function_(node); }

  /** Forward a concrete construct node to the callable. */
  void visit(const ConstructNode& node) override { function_(node); }

  /** Forward a concrete closure node to the callable. */
  void visit(const ClosureNode& node) override { function_(node); }

  /** Forward a concrete block node to the callable. */
  void visit(const BlockNode& node) override { function_(node); }

  /** Forward a concrete branch node to the callable. */
  void visit(const BranchNode& node) override { function_(node); }

  /** Forward a concrete loop node to the callable. */
  void visit(const LoopNode& node) override { function_(node); }

  /** Forward a concrete match node to the callable. */
  void visit(const MatchNode& node) override { function_(node); }

  /** Forward a concrete unsafe node to the callable. */
  void visit(const UnsafeNode& node) override { function_(node); }

  /** Forward a concrete return node to the callable. */
  void visit(const ReturnNode& node) override { function_(node); }

  /** Forward a concrete throw node to the callable. */
  void visit(const ThrowNode& node) override { function_(node); }

  /** Forward a concrete try node to the callable. */
  void visit(const TryNode& node) override { function_(node); }

  /** Forward a concrete loop-exit node to the callable. */
  void visit(const LoopExitNode& node) override { function_(node); }
};
}  // namespace detail

/** Visit one node with a callable that handles every concrete node type. */
template <typename Function>
void visitNode(const SemanticNode& node, const Function& function) {
  detail::NodeVisitorAdapter<Function> visitor(function);
  node.accept(visitor);
}

}  // namespace sun::semantic_analysis::program
