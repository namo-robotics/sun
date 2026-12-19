/** @file Declaration roles shared by registration and semantic records. */
#pragma once

/** Resolves declarations and constructs semantic units. */
namespace sun::semantic_analysis {
/** The source role of a declaration, independent of its resolved type. */
enum class DeclarationKind {
  Module = 0,
  Function = 1,
  Lambda = 2,
  Class = 3,
  Interface = 4,
  Enum = 5,
  Variable = 6,
  Reference = 7,
  Parameter = 8,
  TypeParameter = 9,
  LifetimeParameter = 10,
  Field = 11,
  Variant = 12,
  Binding = 13,
  Alias = 14
};

}  // namespace sun::semantic_analysis
