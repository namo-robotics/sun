/** @file Exact constant evaluation results without host rounding or LLVM
 * objects. */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Distinguishes exact scalar bits, UTF-8 bytes and ordered array elements. */
enum class ConstantEvalResultKind {
  Integer,
  Float,
  String,
  Array,
  NullPointer,
  Zero
};

/** The typed value produced by successful compile-time constant evaluation.
 * Scalar bits use the language type's precision.
 * Arrays nest by dimension, with one entry per element in source order.
 * Strings retain embedded zero bytes. Target layout is applied later.
 */
struct ConstantEvalResult {
  TypeId type;
  ConstantEvalResultKind kind = ConstantEvalResultKind::Integer;
  uint64_t bits = 0;
  std::string text;
  std::vector<ConstantEvalResult> elements;
};

}  // namespace sun::semantic_analysis::program
