/** @file Validates ownership and lifetimes in immutable semantic units. */
#pragma once

#include "semantic_analysis/program/semantic_unit.h"

/** Checks ownership without modifying the published semantic unit. */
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
  void check(const semantic_analysis::program::SemanticUnit& program) const;
};
}  // namespace sun::borrow_checker
