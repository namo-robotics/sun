/** Builds compiler diagnostics from ownership and lifetime errors. */
#include "borrow_checker/borrow_error.h"

#include <cassert>
#include <cstddef>
#include <vector>

#include "support/error.h"
#include "support/source_manager.h"

/** Checks ownership without changing semantic input. */
namespace sun::borrow_checker {
using sun::support::SunError;

SunError buildBorrowCheckError(const std::vector<BorrowError>& errors) {
  assert(!errors.empty() && "no borrow errors to report");

  const BorrowError& first = errors.front();
  auto [sourceLine, prevLine] =
      sun::support::SourceManager::instance().getLineWithContext(
          first.location);
  SunError error(SunError::Kind::Borrow, first.message, first.location,
                 sourceLine, prevLine);
  auto addRelatedBorrows = [&error](const BorrowError& err) {
    for (const auto& related : err.relatedLocations) {
      error.addRelated("related borrow here", related,
                       sun::support::RelatedDiagnostic::Level::Note);
    }
  };
  addRelatedBorrows(first);
  for (size_t i = 1; i < errors.size(); ++i) {
    error.addRelated(errors[i].message, errors[i].location,
                     sun::support::RelatedDiagnostic::Level::Error);
    addRelatedBorrows(errors[i]);
  }
  return error;
}

}  // namespace sun::borrow_checker
