/** @file CaptureMode semantic representation. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Records capture behavior independently of mutable syntax annotations. */
enum class CaptureMode { Move, Copy, Borrow, BorrowMutable };

}  // namespace sun::semantic_analysis::program
