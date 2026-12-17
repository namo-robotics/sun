/** @file ConversionKind semantic representation. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved value and storage conversions, selected during analysis. */
enum class ConversionKind {
  PassValue,
  Move,
  Copy,
  Borrow,
  BorrowMutable,
  ArrayToView,
  RawPointerAsReference,
  BorrowInterface,
  WidenNumeric,
  StaticToRawPointer,
  DereferenceRawPointer,
  CVariadicPromotion,
  ExplicitCast
};

}  // namespace sun::semantic_analysis::program
