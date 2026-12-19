/** @file ConversionKind semantic representation. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved value and storage conversions, selected during analysis. */
enum class ConversionKind {
  PassValue,
  /** Preserve a const method result's representation while applying its
     receiver view. */
  MethodResultView,
  /** Give a null pointer the selected raw pointer type. */
  NullToPointer,
  /** Expose the declared integer representation of an enum without payloads. */
  EnumToInteger,
  Move,
  Copy,
  Borrow,
  BorrowMutable,
  ArrayToView,
  RawPointerAsReference,
  /** Expose a selected storage address without creating a checked loan. */
  AddressOf,
  BorrowInterface,
  /** Transfer an interface owner while selecting an ancestor dispatch table. */
  UpcastInterface,
  WidenNumeric,
  /** Widen integer bits with sign extension, including unsigned return values.
   */
  SignExtendInteger,
  /** Preserve the legacy sign extension of a boolean comparison operand. */
  SignExtendBoolean,
  StaticToRawPointer,
  DereferenceRawPointer,
  CVariadicPromotion,
  ExplicitCast,
  /** Reinterpret equal-width scalar bits without numeric conversion. */
  Bitcast
};

}  // namespace sun::semantic_analysis::program
