/** @file Exports language metadata from the published semantic unit. */
#include "moon_bundling/semantic_metadata_types.h"

#include <cstddef>
#include <string>

#include "ast.pb.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/lifetime_contract.h"
#include "semantic_analysis/declarations/lifetime_kind.h"
#include "semantic_analysis/declarations/lifetime_use.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "support/error.h"
#include "types.pb.h"

/** Builds and loads compiled Moon libraries and their declaration metadata. */
namespace sun::moon_bundling {
namespace pbc = sun::proto::ast;
using namespace semantic_analysis::program;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::EnumDeclarationRecord;
using sun::semantic_analysis::LifetimeContract;
using sun::semantic_analysis::LifetimeKind;
using sun::semantic_analysis::LifetimeUse;

/** Helpers for encoding lifetime contracts in the existing syntax wire format.
 */
namespace {
/** Return the source spelling of a resolved lifetime use. */
std::string lifetimeName(const SemanticUnit& program, LifetimeUse lifetime) {
  switch (lifetime.kind) {
    case LifetimeKind::Elided:
      return "";
    case LifetimeKind::Anonymous:
      return "_";
    case LifetimeKind::Static:
      return "static";
    case LifetimeKind::Receiver:
      return "this";
    case LifetimeKind::Parameter:
      return program.declarations().getDefinedRecord(lifetime.parameter).name;
  }
  support::logAndThrowError("Unknown exported lifetime kind");
}
}  // namespace

pbc::TypeAnnotation exportSemanticType(const SemanticUnit& program, TypeId id,
                                       const LifetimeContract& lifetimes) {
  const auto& type = program.types().getTypeRecord(id);
  pbc::TypeAnnotation output;
  switch (type.kind) {
    case TypeKind::Void:
      output.set_base_name("void");
      break;
    case TypeKind::Bool:
      output.set_base_name("bool");
      break;
    case TypeKind::Char:
      output.set_base_name("char");
      break;
    case TypeKind::Integer:
      output.set_base_name(std::string(type.isSigned ? "i" : "u") +
                           std::to_string(type.bitWidth));
      break;
    case TypeKind::Float:
      output.set_base_name("f" + std::to_string(type.bitWidth));
      break;
    case TypeKind::Nominal: {
      const auto& declaration =
          program.declarations().getDefinedRecord(type.declaration);
      const auto origin = declaration.getSpecialization()
                              ? declaration.getSpecialization()->origin
                              : type.declaration;
      output.set_base_name(
          program.declarations().getDefinedRecord(origin).name);
      output.set_declaration_persistent_id(
          program.persistentId(origin).encoding());
      if (declaration.getSpecialization()) {
        for (auto argument : declaration.getSpecialization()->arguments) {
          *output.add_type_arguments() = exportSemanticType(program, argument);
        }
      }
      break;
    }
    case TypeKind::Reference:
    case TypeKind::Pointer:
    case TypeKind::StaticPointer:
    case TypeKind::Array:
      output.set_base_name(type.kind == TypeKind::Reference       ? "ref"
                           : type.kind == TypeKind::Pointer       ? "raw_ptr"
                           : type.kind == TypeKind::StaticPointer ? "static_ptr"
                                                                  : "array");
      *output.mutable_element_type() =
          exportSemanticType(program, type.element);
      if (type.kind == TypeKind::Reference) {
        output.set_const_ref(!type.isMutable);
      }
      for (auto dimension : type.dimensions) {
        output.add_array_dimensions()->set_size(dimension);
      }
      break;
    case TypeKind::Function:
    case TypeKind::Lambda:
      output.set_base_name(type.kind == TypeKind::Function ? "fn" : "lambda");
      output.set_can_error(type.canThrow);
      output.set_requires_unsafe(type.requiresUnsafe);
      output.set_ref_env(type.hasRefEnvironment);
      *output.mutable_return_type() = exportSemanticType(
          program, type.result,
          lifetimes.results.empty() ? LifetimeContract{}
                                    : lifetimes.results.front());
      for (size_t i = 0; i < type.parameters.size(); ++i) {
        *output.add_param_types() = exportSemanticType(
            program, type.parameters[i],
            i < lifetimes.parameters.size() ? lifetimes.parameters[i]
                                            : LifetimeContract{});
      }
      break;
    default:
      support::logAndThrowError(
          "Cannot export an unresolved or expression-only semantic type");
  }
  output.set_lifetime_name(lifetimeName(program, lifetimes.lifetime));
  auto* arguments = type.kind == TypeKind::Reference
                        ? output.mutable_element_type()
                        : &output;
  for (auto lifetime : lifetimes.arguments) {
    arguments->add_lifetime_arguments(lifetimeName(program, lifetime));
  }
  return output;
}

void exportSemanticConstant(const SemanticUnit& program,
                            const ConstantEvalResult& value,
                            pbc::ConstantValue& output) {
  const auto& type = program.types().getTypeRecord(value.type);
  const auto& representation =
      type.kind == TypeKind::Nominal &&
              program.declarations()
                      .getDefinedRecord(type.declaration)
                      .getKind() == DeclarationKind::Enum
          ? program.types().getTypeRecord(
                program.declarations()
                    .getDefinedRecord<EnumDeclarationRecord>(type.declaration)
                    .underlyingType)
          : type;
  switch (value.kind) {
    case ConstantEvalResultKind::Integer:
      output.set_integer_bits(value.bits);
      output.set_bit_width(representation.kind == TypeKind::Bool ? 1
                           : representation.kind == TypeKind::Char
                               ? 32
                               : representation.bitWidth);
      break;
    case ConstantEvalResultKind::Float:
      output.set_float_bits(value.bits);
      output.set_bit_width(type.bitWidth);
      break;
    case ConstantEvalResultKind::String:
      output.set_text(value.text);
      break;
    case ConstantEvalResultKind::Array:
      output.mutable_array();
      for (const auto& element : value.elements) {
        exportSemanticConstant(program, element,
                               *output.mutable_array()->add_elements());
      }
      break;
    default:
      support::logAndThrowError(
          "Moon constant metadata cannot represent this semantic value");
  }
}
}  // namespace sun::moon_bundling
