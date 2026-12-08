/** @file Concrete node copying, visitor dispatch and structural children. */
#include <initializer_list>

#include "semantic_analysis/program/semantic_node_visitor.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Shared helpers for enumerating optional structural children. */
namespace {
/** Preserve operand order while omitting absent optional child IDs. */
std::vector<NodeId> presentChildren(std::initializer_list<NodeId> children) {
  std::vector<NodeId> result;
  result.reserve(children.size());
  for (const auto& child : children) {
    if (child) {
      result.push_back(child);
    }
  }
  return result;
}
}  // namespace

std::unique_ptr<SemanticNode> ConstantNode::clone() const {
  return std::make_unique<ConstantNode>(*this);
}

void ConstantNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> ConstantNode::children() const { return {}; }

std::unique_ptr<SemanticNode> StorageNode::clone() const {
  return std::make_unique<StorageNode>(*this);
}

void StorageNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> StorageNode::children() const { return {}; }

std::unique_ptr<SemanticNode> LoadNode::clone() const {
  return std::make_unique<LoadNode>(*this);
}

void LoadNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> LoadNode::children() const {
  return presentChildren({storage});
}

std::unique_ptr<SemanticNode> FieldNode::clone() const {
  return std::make_unique<FieldNode>(*this);
}

void FieldNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> FieldNode::children() const {
  return presentChildren({base});
}

std::unique_ptr<SemanticNode> IndexNode::clone() const {
  return std::make_unique<IndexNode>(*this);
}

void IndexNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> IndexNode::children() const {
  return presentChildren({base, index});
}

std::unique_ptr<SemanticNode> AssignNode::clone() const {
  return std::make_unique<AssignNode>(*this);
}

void AssignNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> AssignNode::children() const {
  return presentChildren({storage, value});
}

std::unique_ptr<SemanticNode> ConvertNode::clone() const {
  return std::make_unique<ConvertNode>(*this);
}

void ConvertNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> ConvertNode::children() const {
  return presentChildren({value});
}

std::unique_ptr<SemanticNode> CallNode::clone() const {
  return std::make_unique<CallNode>(*this);
}

void CallNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> CallNode::children() const { return arguments; }

std::unique_ptr<SemanticNode> ConstructNode::clone() const {
  return std::make_unique<ConstructNode>(*this);
}

void ConstructNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> ConstructNode::children() const { return arguments; }

std::unique_ptr<SemanticNode> ClosureNode::clone() const {
  return std::make_unique<ClosureNode>(*this);
}

void ClosureNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> ClosureNode::children() const {
  std::vector<NodeId> result;
  const auto add = [&](NodeId child) {
    if (child) {
      result.push_back(child);
    }
  };
  for (const auto& capture : captures) {
    add(capture.value);
  }
  return result;
}

std::unique_ptr<SemanticNode> BlockNode::clone() const {
  return std::make_unique<BlockNode>(*this);
}

void BlockNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> BlockNode::children() const { return operations; }

std::unique_ptr<SemanticNode> BranchNode::clone() const {
  return std::make_unique<BranchNode>(*this);
}

void BranchNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> BranchNode::children() const {
  return presentChildren({condition, thenBlock, elseBlock});
}

std::unique_ptr<SemanticNode> LoopNode::clone() const {
  return std::make_unique<LoopNode>(*this);
}

void LoopNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> LoopNode::children() const {
  return presentChildren({condition, body, step});
}

std::unique_ptr<SemanticNode> MatchNode::clone() const {
  return std::make_unique<MatchNode>(*this);
}

void MatchNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> MatchNode::children() const {
  std::vector<NodeId> result;
  const auto add = [&](NodeId child) {
    if (child) {
      result.push_back(child);
    }
  };
  add(value);
  for (const auto& arm : arms) {
    add(arm.pattern);
    add(arm.body);
  }
  return result;
}

std::unique_ptr<SemanticNode> UnsafeNode::clone() const {
  return std::make_unique<UnsafeNode>(*this);
}

void UnsafeNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> UnsafeNode::children() const {
  return presentChildren({body});
}

std::unique_ptr<SemanticNode> ReturnNode::clone() const {
  return std::make_unique<ReturnNode>(*this);
}

void ReturnNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> ReturnNode::children() const {
  return presentChildren({value});
}

std::unique_ptr<SemanticNode> ThrowNode::clone() const {
  return std::make_unique<ThrowNode>(*this);
}

void ThrowNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> ThrowNode::children() const {
  return presentChildren({value});
}

std::unique_ptr<SemanticNode> TryNode::clone() const {
  return std::make_unique<TryNode>(*this);
}

void TryNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> TryNode::children() const {
  std::vector<NodeId> result;
  const auto add = [&](NodeId child) {
    if (child) {
      result.push_back(child);
    }
  };
  add(body);
  for (const auto& handler : handlers) {
    add(handler.body);
  }
  return result;
}

std::unique_ptr<SemanticNode> LoopExitNode::clone() const {
  return std::make_unique<LoopExitNode>(*this);
}

void LoopExitNode::accept(SemanticNodeVisitor& visitor) const {
  visitor.visit(*this);
}

std::vector<NodeId> LoopExitNode::children() const { return {}; }

}  // namespace sun::semantic_analysis::program
