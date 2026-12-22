/** @file Semantic declaration metadata and records. */
#pragma once

#include "semantic_analysis/declarations/lifetime_kind.h"
#include "semantic_analysis/program/ids.h"

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** A lifetime at one type use, excluded from persistent type identity. */
struct LifetimeUse {
  LifetimeKind kind = LifetimeKind::Elided;
  DeclarationId parameter;
};

}  // namespace sun::semantic_analysis
