/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/program/declarations/lifetime_kind.h"
#include "semantic_analysis/program/ids.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** A lifetime at one type use, excluded from persistent type identity. */
struct LifetimeUse {
  LifetimeKind kind = LifetimeKind::Elided;
  DeclarationId parameter;
};

}  // namespace sun::semantic_analysis::program
