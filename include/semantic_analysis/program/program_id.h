/** @file Process-local identities for semantic programs. */
#pragma once

#include <cstdint>

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Identifies one semantic program; zero means unassigned, never a portable ID.
 */
using ProgramId = uint64_t;

/** Allocate a unique nonzero ID across threads; throw if the counter is
 * exhausted. */
ProgramId createProgramId();

}  // namespace sun::semantic_analysis::program
