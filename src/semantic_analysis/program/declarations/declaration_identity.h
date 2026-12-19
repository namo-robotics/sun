/** @file Semantic declaration metadata and records. */
#pragma once

#include <optional>

#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/declarations/specialization.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Identity inputs available before a declaration's description is complete. */
struct DeclarationIdentity {
  /** Artifact key assigned by the registry and retained in published copies. */
  std::optional<semantic_analysis::PersistentDeclarationId> persistentId;
  /** Generic origin and arguments of a concrete instance, when present. */
  std::optional<Specialization> specialization;
};

}  // namespace sun::semantic_analysis::program
