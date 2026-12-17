/** @file Published semantic program and its source and initialization mappings.
 */
#pragma once

#include <vector>

#include "semantic_analysis/program/declaration_table.h"
#include "semantic_analysis/program/initialization.h"
#include "semantic_analysis/program/semantic_tree.h"
#include "semantic_analysis/program/type_table.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Owns the read-only semantic tree, tables and whole-program metadata. */
class SemanticProgram {
  friend class SemanticProgramBuilder;
  ProgramId programId_ = createProgramId();
  SemanticTree tree_{programId_};
  TypeTable types_{programId_};
  DeclarationTable declarations_{programId_};
  std::vector<SourceSpan> syntax_;
  std::vector<Initialization> initialization_;
  /** Create storage privately for one builder. */
  SemanticProgram() = default;

 public:
  /** Prevent copying the identity of a published program. */
  SemanticProgram(const SemanticProgram&) = delete;
  /** Prevent replacing published storage. */
  SemanticProgram& operator=(const SemanticProgram&) = delete;

  /** Read the operation tree; function declarations retain its body roots. */
  const SemanticTree& tree() const { return tree_; }

  /** Read the program's language type table. */
  const TypeTable& types() const { return types_; }

  /** Read the program's resolved declaration table. */
  const DeclarationTable& declarations() const { return declarations_; }

  /** Read the owned source range for prepared syntax. */
  const SourceSpan& source(SyntaxId id) const {
    return syntax_[id.checkedIndex(programId_, syntax_.size())];
  }

  /** Return all concrete operations originating from one source node. */
  std::vector<NodeId> instances(SyntaxId id) const;
  /** Return declarations associated with a source node, including generated
   * ones. */
  std::vector<DeclarationId> declarationsFor(SyntaxId id) const;

  /** Read startup operations in the order selected by semantic analysis. */
  const std::vector<Initialization>& initializationOrder() const {
    return initialization_;
  }
};

}  // namespace sun::semantic_analysis::program
