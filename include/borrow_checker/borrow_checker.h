/** @file Validates ownership and lifetimes in immutable semantic programs. */
#pragma once

#include "semantic_analysis/program/semantic_program.h"

/** Checks ownership without modifying the published semantic program. */
namespace sun::borrow_checker {
/** Validates moves, borrows, initialization and lifetime rules.
 * For example, checking rejects a read of storage after its owner moves.
 * Checking neither takes ownership nor supplies data to code generation.
 */
class BorrowChecker {
 public:
  /** Validate one program before executable code generation.
   * @param program Published semantic operations and their ownership effects.
   * Throws a compiler diagnostic when an ownership or lifetime rule fails.
   */
  void check(const semantic_analysis::program::SemanticProgram& program) const;
};
}  // namespace sun::borrow_checker
