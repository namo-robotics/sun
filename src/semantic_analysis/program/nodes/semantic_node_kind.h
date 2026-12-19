/** @file SemanticNodeKind semantic representation. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Identifies the concrete node type for explicit dispatch during a tree walk.
 */
enum class SemanticNodeKind {
  Constant,
  IntegerBinary,
  Floating,
  Compare,
  Storage,
  Load,
  Dereference,
  Materialize,
  Field,
  Index,
  ArrayQuery,
  TypeQuery,
  TypeTest,
  Intrinsic,
  StaticPointerQuery,
  RawMemory,
  Assign,
  Evaluate,
  Convert,
  Call,
  FunctionValue,
  Construct,
  Closure,
  Block,
  Branch,
  Loop,
  Iterate,
  Match,
  Unsafe,
  Return,
  Throw,
  Try,
  LoopExit
};

}  // namespace sun::semantic_analysis::program
