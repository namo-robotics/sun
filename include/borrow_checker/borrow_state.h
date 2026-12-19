// include/borrow_checker/borrow_state.h
// Tracks active borrows for all variables in the current analysis context

#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "borrow_checker/loan.h"

/** Checks ownership and lifetimes so references cannot outlive their values. */
namespace sun::borrow_checker {

/**
 * Tracks the borrow state of all variables during analysis
 * Enforces Rust-style borrow rules:
 * - At any given time, either ONE mutable borrow OR any number of shared
 * borrows
 * - Cannot mutate a variable while it has active borrows (unless through the
 * borrow)
 * - Borrows are invalidated when they go out of scope
 */
class BorrowState {
 public:
  /** Creates an instance with its default state. */
  BorrowState() = default;

  /**
   * Attempt to create a new borrow
   * Returns error if this would violate borrow rules
   */
  BorrowCheckResult addBorrow(const std::string& borrowedVar,
                              const std::string& refName, BorrowKind kind,
                              size_t scopeDepth,
                              const sun::support::SourceLocation& loc);

  /**
   * Check if we can mutate a variable directly (not through a reference)
   * Mutation is blocked if there are any active borrows
   */
  BorrowCheckResult canMutateDirectly(const std::string& var) const;

  /**
   * Check if we can mutate through a specific reference
   * Only allowed if this is the only active mutable borrow
   */
  BorrowCheckResult canMutateThroughRef(const std::string& refName) const;

  /**
   * Check if we can read a variable
   * Reading is always allowed unless there's an active mutable borrow by
   * another ref
   */
  BorrowCheckResult canRead(const std::string& var,
                            const std::string& throughRef = "") const;

  /**
   * Called when exiting a scope - invalidates borrows at or deeper than
   * scopeDepth
   */
  void exitScope(size_t scopeDepth);

  /** Release the loan held by one temporary reference after its call completes.
   * @param refName Identity of the temporary reference being released.
   */
  void releaseBorrow(const std::string& refName);

  /** Keeps existing loans on storage alive when a holder moves to an outer
   * scope. */
  void retainBorrows(const std::string& target, size_t scopeDepth);

  /**
   * Get all active loans for a variable (for error reporting)
   */
  std::vector<Loan> getActiveLoans(const std::string& var) const;

  /**
   * Check if a name refers to an active reference
   */
  bool isActiveRef(const std::string& name) const;

 private:
  /// Maps variable name -> list of active loans on that variable
  std::unordered_map<std::string, std::vector<Loan>> loans_;

  /// Maps reference name -> target variable (for quick lookup)
  std::unordered_map<std::string, std::string> refToTarget_;
};

}  // namespace sun::borrow_checker
