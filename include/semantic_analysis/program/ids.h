/** @file Local record IDs sharing program identity and table position. */
#pragma once

#include <cstddef>

#include "semantic_analysis/program/program_id.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Shared program identity and table position for local record IDs.
 * This base supplies storage and checks; each derived ID defines same-kind
 * equality so a TypeId cannot be compared with a SemanticNodeId accidentally.
 */
class RecordId {
  /** Program containing this record; zero means unassigned. */
  ProgramId programId_ = 0;
  /** One-based table position; zero means absent. */
  size_t index_ = 0;

 protected:
  /** Construct an absent record reference. */
  RecordId() = default;

  /** Identify a record within the supplied program. */
  RecordId(ProgramId programId, size_t index)
      : programId_(programId), index_(index) {}

  /** Compare storage shared by two IDs of the same concrete kind. */
  bool sameRecord(const RecordId& other) const {
    return programId_ == other.programId_ && index_ == other.index_;
  }

 public:
  /** Return the one-based table position, or zero for an absent index. */
  size_t index() const { return index_; }

  /** Report whether both the program identity and record index are assigned. */
  explicit operator bool() const { return programId_ != 0 && index_ != 0; }

  /** Reject absent, foreign or out-of-range references and return a zero-based
   * vector index. */
  size_t checkedIndex(ProgramId programId, size_t size) const;
};

/** A local ID for prepared syntax, including templates shared by instances. */
struct SyntaxId final : RecordId {
  /** Construct an absent reference. */
  SyntaxId() = default;

  /** Construct a local ID allocated by the program builder. */
  SyntaxId(ProgramId programId, size_t index) : RecordId(programId, index) {}

  /** Compare local IDs of this record kind, including program identity. */
  bool operator==(const SyntaxId& other) const { return sameRecord(other); }
};

/** A local ID for a resolved node in a SemanticTree. */
struct SemanticNodeId final : RecordId {
  /** Construct an absent reference. */
  SemanticNodeId() = default;

  /** Construct a local ID allocated by the program builder. */
  SemanticNodeId(ProgramId programId, size_t index)
      : RecordId(programId, index) {}

  /** Compare local IDs of this record kind, including program identity. */
  bool operator==(const SemanticNodeId& other) const {
    return sameRecord(other);
  }
};

/** A local ID for a language type in the program type table. */
struct TypeId final : RecordId {
  /** Construct an absent reference. */
  TypeId() = default;

  /** Construct a local ID allocated by the program builder. */
  TypeId(ProgramId programId, size_t index) : RecordId(programId, index) {}

  /** Compare local IDs of this record kind, including program identity. */
  bool operator==(const TypeId& other) const { return sameRecord(other); }
};

/** A local ID for a declaration within its semantic program. */
struct DeclarationId final : RecordId {
  /** Construct an absent reference. */
  DeclarationId() = default;

  /** Construct a local ID allocated by the program builder. */
  DeclarationId(ProgramId programId, size_t index)
      : RecordId(programId, index) {}

  /** Compare local IDs of this record kind, including program identity. */
  bool operator==(const DeclarationId& other) const {
    return sameRecord(other);
  }
};

}  // namespace sun::semantic_analysis::program
