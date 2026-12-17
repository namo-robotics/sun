/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A closure environment slot in stable capture order. */
struct CaptureDescription {
  DeclarationId declaration;
  TypeId type;
  /** Whether the captured slot is read-only inside the callable. */
  bool isConst = false;
};

}  // namespace sun::semantic_analysis::program
