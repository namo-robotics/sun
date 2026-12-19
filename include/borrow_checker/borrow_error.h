/** @file Borrow diagnostics independent of executable syntax. */
#pragma once

#include <string>
#include <vector>

#include "support/error.h"
#include "support/source_location.h"

/** Checks ownership and lifetimes without changing published input. */
namespace sun::borrow_checker {

/**
 * A single borrow checking error with source location and optional related
 * locations. Rendering in the standard compiler format (source line and
 * caret) is done by the driver, which has the source text at hand.
 */
struct BorrowError {
  std::string message;
  sun::support::SourceLocation location;
  std::vector<sun::support::SourceLocation>
      relatedLocations;  // Where conflicting borrows occurred
};

/**
 * Turn the borrow errors of one compilation into the single error the driver
 * throws. The first error gives the message and location; every other error
 * and related borrow rides along as a related diagnostic, so printing the
 * error shows them all with carets and a tool catching it (the language
 * server) can point at each one in the source. Requires a non-empty list.
 */
sun::support::SunError buildBorrowCheckError(
    const std::vector<BorrowError>& errors);

}  // namespace sun::borrow_checker
