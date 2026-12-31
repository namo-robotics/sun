/** @file Semantic declaration metadata and records. */
#pragma once

/** Shares declaration data between registration, checking, and publication. */
namespace sun::semantic_analysis {

/** Explains why a declaration may legitimately have no executable body. */
enum class DefinitionKind {
  Data,
  Executable,
  Imported,
  Template,
  Foreign,
  Contract
};

}  // namespace sun::semantic_analysis
