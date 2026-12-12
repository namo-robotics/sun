/** @file Handler semantic representation. */
#pragma once

#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A typed exception handler with a selected local binding. */
struct Handler {
  DeclarationId binding;
  SemanticNodeId body;
};

}  // namespace sun::semantic_analysis::program
