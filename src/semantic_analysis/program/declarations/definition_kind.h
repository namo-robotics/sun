/** @file Semantic declaration metadata and records. */
#pragma once

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Explains why a declaration may legitimately have no executable body. */
enum class DefinitionKind {
  Data,
  Executable,
  Imported,
  Template,
  Foreign,
  Contract
};

}  // namespace sun::semantic_analysis::program
