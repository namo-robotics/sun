/** @file PatternKind semantic representation. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Distinguishes equality patterns, enum cases, typed payloads and wildcards.
 */
enum class PatternKind { Value, Variant, Type, Wildcard };

}  // namespace sun::semantic_analysis::program
