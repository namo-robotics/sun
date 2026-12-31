/** @file Completion state shared by semantic storage and construction. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
/** Tracks construction of type records and operation nodes.
 * Declaration records use DeclarationState for contract and body readiness;
 * the builder projects their completion into this simpler state for queries.
 */
enum class RecordState { Reserved, Complete, Failed };
}  // namespace sun::semantic_analysis::program
