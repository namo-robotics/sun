/** @file MatchArm semantic representation. */
#pragma once

#include <vector>

#include "semantic_analysis/program/nodes/pattern_binding.h"
#include "semantic_analysis/program/nodes/pattern_kind.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A selected match case and its structured body. */
struct MatchArm {
  SemanticNodeId pattern;
  SemanticNodeId body;
  PatternKind kind = PatternKind::Value;
  /** Selected variant declarations preserve negative tags and covered sets. */
  std::vector<DeclarationId> variants;
  TypeId bindingType;
  std::vector<PatternBinding> bindings;
  /** Source of a resolved pattern that no longer has a value operand. */
  SourceOrigin origin;
};

}  // namespace sun::semantic_analysis::program
