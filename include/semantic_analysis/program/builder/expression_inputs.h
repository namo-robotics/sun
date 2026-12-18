/** @file Resolved inputs supplied to semantic builder operations. */
#pragma once
#include "semantic_analysis/program/semantic_program.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata used when assembling a conversion. */
struct ConvertOptions {
  DeclarationId method = {};
  std::optional<IntegerConversion> integerConversion = {};
  std::optional<FloatingConversion> floatingConversion = {};
  bool retainPointerLifetime = false;
};

/** Resolved metadata used when assembling aggregate construction. */
struct ConstructOptions {
  DeclarationId variant = {};
  std::vector<DeclarationId> fields = {};
};

/** Resolved aggregate construction, with operands in source evaluation order.
 * For example, a field literal supplies corresponding fields and arguments.
 */
struct ResolvedConstruction {
  TypeId type;
  SourceOrigin origin;
  DeclarationId constructor;
  std::vector<SemanticNodeId> arguments;
  DeclarationId variant;
  std::vector<DeclarationId> fields;
};

}  // namespace sun::semantic_analysis::program
