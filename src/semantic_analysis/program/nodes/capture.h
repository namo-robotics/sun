/** @file Capture semantic representation. */
#pragma once

#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/capture_mode.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** One environment entry in the analyzer's chosen capture order. */
struct Capture {
  DeclarationId declaration;
  SemanticNodeId value;
  CaptureMode mode;
};

}  // namespace sun::semantic_analysis::program
