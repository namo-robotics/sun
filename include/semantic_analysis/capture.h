/** @file Closure bindings selected during frontend analysis. */
#pragma once
#include <string>

#include "semantic_analysis/declaration_id.h"
#include "types/types.h"

/** Resolves declarations and checks Sun programs. */
namespace sun::semantic_analysis {
/**
 * How a lambda takes hold of a variable from the enclosing scope. These are
 * the three mutually exclusive ways; whether the binding is writable inside
 * the lambda is a separate question (Capture::isConst).
 */
enum class CaptureKind {
  // Not named in the capture list: the closure gets a copy it may only read.
  // A compound value cannot be captured this way — the copy would alias.
  ByValue,
  // `[x]`: the closure owns the value. A compound moves in and the scope
  // that built the closure drops it; a scalar is copied. Either way it is
  // the closure's to change.
  Owned,
  // `[ref x]`, or `[const ref x]` when isConst: a borrow of the original.
  // The env slot holds the referent's address, and the borrow checker holds
  // a loan on it — mutable for `ref`, shared for `const ref`.
  Borrow,
};

/** A variable captured from an enclosing scope by a lambda. */
struct Capture {
  std::string name;
  sun::types::TypePtr type;
  CaptureKind kind = CaptureKind::ByValue;
  // The binding cannot be written inside the lambda. Always true for
  // `[const ref x]`; also true when a by-value capture picked up a `const`
  // variable, which stays constant however it was captured.
  bool isConst = false;
  sun::semantic_analysis::DeclarationId declarationId;
};

}  // namespace sun::semantic_analysis
