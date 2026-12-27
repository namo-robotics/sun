/** @file Source and type queries independent of annotated syntax. */
#include "lsp/semantic_queries.h"

#include <cstddef>
#include <string>
#include <vector>

#include "lsp/declarations.h"
#include "semantic_analysis/declarations/records/declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "support/error.h"
#include "support/source_location.h"

/** Provides compiler-backed editor features through the language server
 * protocol. */
namespace sun::lsp {
/** Helpers for comparing owned source locations with editor syntax ranges. */
namespace {
/** Match a source expression without relying on pointer or frontend identities.
 */
bool matches(const sun::support::SourceLocation& span,
             const sun::support::SourceLocation& position) {
  return span.offset == position.offset &&
         span.endOffset.value_or(span.offset) ==
             position.endOffset.value_or(position.offset) &&
         (span.filePath == position.filePath ||
          (span.filePath && position.filePath &&
           normalizePath(*span.filePath) == normalizePath(*position.filePath)));
}
}  // namespace

const semantic::TypeRecord* SemanticQueries::type(semantic::TypeId id) const {
  if (!id) {
    return nullptr;
  }
  if (program_) {
    return &program_->types().getTypeRecord(id);
  }
  return partial_ ? partial_->type(id) : nullptr;
}

const sun::semantic_analysis::DeclarationRecord* SemanticQueries::declaration(
    semantic::DeclarationId id) const {
  if (!id) {
    return nullptr;
  }
  if (program_) {
    return &program_->declarations().getDefinedRecord(id);
  }
  return partial_ ? partial_->declaration(id) : nullptr;
}

const sun::support::SourceLocation& SemanticQueries::source(
    semantic::SyntaxId id) const {
  if (program_) {
    return program_->source(id);
  }
  if (partial_) {
    return partial_->source(id);
  }
  sun::support::logAndThrowError("Source query has no semantic analysis");
}

std::vector<semantic::DeclarationId> SemanticQueries::declarations() const {
  if (program_) {
    return program_->declarations().ids();
  }
  return partial_ ? partial_->declarations()
                  : std::vector<semantic::DeclarationId>{};
}

const semantic::SourceValue* SemanticQueries::valueAt(
    const sun::support::SourceLocation& position) const {
  if (!program_ && !partial_) {
    return nullptr;
  }
  const auto& values =
      program_ ? program_->sourceValues() : partial_->sourceValues();
  const semantic::SourceValue* selected = nullptr;
  for (const auto& value : values) {
    if (!matches(source(value.origin.syntax), position)) {
      continue;
    }
    if (!selected ||
        value.origin.instance.index() < selected->origin.instance.index()) {
      selected = &value;
    }
  }
  return selected;
}

semantic::DeclarationId SemanticQueries::declarationAt(
    const sun::support::SourceLocation& position,
    const std::string& name) const {
  semantic::DeclarationId selected;
  for (auto id : declarations()) {
    const auto* record = declaration(id);
    if (!name.empty() && record->name != name) {
      continue;
    }
    for (const auto& origin : record->origins) {
      if (matches(source(origin.syntax), position)) {
        if (type(record->getType())) {
          return id;
        }
        if (!selected) {
          selected = id;
        }
      }
    }
  }
  return selected;
}

semantic::TypeId SemanticQueries::typeAt(
    const sun::support::SourceLocation& position,
    const std::string& name) const {
  if (!name.empty()) {
    if (const auto* record = declaration(declarationAt(position, name))) {
      if (type(record->getType())) {
        return record->getType();
      }
    }
  }
  if (const auto* value = valueAt(position)) {
    if (const auto* selected = declaration(value->target)) {
      const auto* declaredType = type(selected->getType());
      if (declaredType && declaredType->kind == semantic::TypeKind::Reference &&
          selected->name != "this") {
        return selected->getType();
      }
    }
    if (type(value->type)) {
      return value->type;
    }
  }
  return {};
}

std::string SemanticQueries::renderType(
    semantic::TypeId id, const SemanticBindings& bindings) const {
  const auto* record = type(id);
  if (!record) {
    return "?";
  }
  for (const auto& [name, bound] : bindings) {
    if (bound == id) {
      return name;
    }
  }
  using semantic::TypeKind;
  switch (record->kind) {
    case TypeKind::Void:
      return "void";
    case TypeKind::Bool:
      return "bool";
    case TypeKind::Char:
      return "char";
    case TypeKind::NullPointer:
      return "null";
    case TypeKind::Integer:
      return std::string(record->isSigned ? "i" : "u") +
             std::to_string(record->bitWidth);
    case TypeKind::Float:
      return "f" + std::to_string(record->bitWidth);
    case TypeKind::Reference:
      return std::string(record->isMutable ? "ref " : "const ref ") +
             renderType(record->element, bindings);
    case TypeKind::Pointer:
      return "raw_ptr<" + renderType(record->element, bindings) + ">";
    case TypeKind::StaticPointer:
      return "static_ptr<" + renderType(record->element, bindings) + ">";
    case TypeKind::Array: {
      std::string result = "array<" + renderType(record->element, bindings);
      for (auto dimension : record->dimensions) {
        result += ", " + std::to_string(dimension);
      }
      return result + ">";
    }
    case TypeKind::Function:
    case TypeKind::Lambda: {
      const bool lambda = record->kind == TypeKind::Lambda;
      std::string result =
          lambda ? (record->hasRefEnvironment ? "<'_>" : "") : "function ";
      result += "(";
      for (size_t i = 0; i < record->parameters.size(); ++i) {
        if (i) {
          result += ", ";
        }
        result += renderType(record->parameters[i], bindings);
      }
      result += lambda ? ") => " : ") ";
      result += renderType(record->result, bindings);
      if (record->canThrow) {
        result += " throws";
      }
      return result;
    }
    case TypeKind::Nominal: {
      const auto* nominal = declaration(record->declaration);
      if (bindings.empty() || !nominal || !nominal->getSpecialization() ||
          nominal->getSpecialization()->arguments.empty()) {
        return record->name;
      }
      std::string result = record->name.substr(0, record->name.find('<'));
      const auto& arguments = nominal->getSpecialization()->arguments;
      for (size_t i = 0; i < arguments.size(); ++i) {
        result += i ? ", " : "<";
        result += renderType(arguments[i], bindings);
      }
      return result + ">";
    }
    case TypeKind::Slice:
      return "slice";
    case TypeKind::Module:
    case TypeKind::TypeParameter:
      return record->name;
  }
  return "?";
}

}  // namespace sun::lsp
