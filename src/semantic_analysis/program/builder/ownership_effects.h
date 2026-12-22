/** @file Resolves ownership effects using a separate construction helper. */
#pragma once
#include <cstddef>
#include <set>

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
class SemanticUnit;

/** Helpers used while constructing a semantic unit. */
namespace builder_detail {
/** Compute transfers and cleanup effects from the unit's completed operations.
 * For example, consuming a match payload also consumes its containing value.
 * @param program Completed semantic operations to inspect.
 * @param transfers Receives identities of consumed aggregate results.
 * @param cleanup Receives identities of explicit destructor calls.
 */
void completeOwnershipEffects(const SemanticUnit& program,
                              std::set<size_t>& transfers,
                              std::set<size_t>& cleanup);
}  // namespace builder_detail
}  // namespace sun::semantic_analysis::program
