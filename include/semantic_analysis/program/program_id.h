/** @file Process-local identities for semantic programs. */
#pragma once

#include <cstdint>

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A process-local ID for one semantic program; zero means unassigned.
 * This is not a persistent ID.
 */
using ProgramId = uint64_t;

/** Allocate a unique nonzero process-local ID across threads; throw if the
 * counter is exhausted. */
ProgramId createProgramId();

}  // namespace sun::semantic_analysis::program
