/** @file Typed identities for records in one semantic program. */
#pragma once

#include <cstddef>
#include <memory>
#include <utility>

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A typed, session-local table identity; never a portable symbol identity. */
template <typename Tag>
class Id {
  std::shared_ptr<const int> owner_;
  size_t index_ = 0;
  friend class StorageIdentity;

  /** Allocate an identity tied to a program's lifetime token. */
  Id(std::shared_ptr<const int> owner, size_t index)
      : owner_(std::move(owner)), index_(index) {}

 public:
  /** Construct an absent reference. */
  Id() = default;

  /** Return the local table index for diagnostics, not serialization. */
  size_t index() const { return index_; }

  /** Report whether a reference is present. */
  explicit operator bool() const { return index_ != 0; }

  /** Compare both program ownership and table position. */
  bool operator==(const Id& other) const {
    return owner_ == other.owner_ && index_ == other.index_;
  }

  /** Report distinct program-local identities. */
  bool operator!=(const Id& other) const { return !(*this == other); }
};

/** Distinguishes syntax identities from resolved operations. */
struct SyntaxTag {};

/** Distinguishes resolved operations from other records. */
struct NodeTag {};

/** Distinguishes semantic types from other records. */
struct TypeTag {};

/** Distinguishes program declarations from legacy unscoped indices. */
struct DeclarationTag {};

/** Identifies prepared syntax, including templates shared by instances. */
using SyntaxId = Id<SyntaxTag>;
/** Identifies an operation in a SemanticTree. */
using NodeId = Id<NodeTag>;
/** Identifies a language type without a mutable TypePtr. */
using TypeId = Id<TypeTag>;
/** Qualifies a declaration's existing table index with program ownership. */
using DeclarationId = Id<DeclarationTag>;

}  // namespace sun::semantic_analysis::program
