/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declaration_registry.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Retains existing declaration categories and artifact identity rules. */
using DeclarationKind = semantic_analysis::DeclarationKind;

}  // namespace sun::semantic_analysis::program
