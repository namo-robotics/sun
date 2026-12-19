/** @file Retains source ranges and semantic results for editor queries. */
#include "construction_checks.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/source.h"
#include "support/source_location.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {
using builder_detail::require;

sun::support::SourceLocation SemanticUnitBuilder::source(SyntaxId id) const {
  return active().source(id);
}

void SemanticUnitBuilder::addSourceValue(const SourceValue& value) {
  auto& program = active();
  program.source(value.origin.syntax);
  if (value.type) {
    value.type.checkedIndex(program.programId_, types_.size());
  }
  if (value.target) {
    program.declarations_.getDeclarationPosition(value.target);
  }
  if (value.origin.instance) {
    program.declarations_.getDeclarationPosition(value.origin.instance);
  }
  program.sourceValues_.push_back(value);
}

SyntaxId SemanticUnitBuilder::addSyntax(
    const sun::support::SourceLocation& source) {
  auto& p = active();
  require((!source.filePath || !source.filePath->empty()) &&
              source.offset >= 0 &&
              source.offset <= source.endOffset.value_or(source.offset),
          "Invalid semantic source range");
  p.syntax_.push_back(source);
  return SyntaxId(p.programId_, p.syntax_.size());
}

}  // namespace sun::semantic_analysis::program
