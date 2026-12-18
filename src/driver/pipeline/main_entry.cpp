/** Adapts fallible entrypoints to native or JIT return values. */
#include "driver/driver.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"
#include "support/position.h"

/** Coordinates compilation and execution of program entrypoints. */
namespace sun::driver {

void Driver::prepareMainEntry(
    const semantic_analysis::program::SemanticUnit& program, bool execute) {
  using namespace semantic_analysis::program;
  if (!ownBundleHash_.empty()) {
    return;
  }
  for (auto id : program.declarations().ids()) {
    const auto& declaration = program.declarations().get(id);
    if (declaration.getKind() != DeclarationKind::Function ||
        declaration.owner || declaration.name != "main") {
      continue;
    }
    const auto& signature = program.types().get(declaration.getType());
    const auto& result = program.types().get(signature.result);
    const auto& source = program.source(declaration.origins.front().syntax);
    const sun::support::Position position(
        static_cast<int>(source.line), static_cast<int>(source.column),
        static_cast<int>(source.begin), source.file);
    if (signature.canThrow && !signature.parameters.empty()) {
      bool valid = signature.parameters.size() == 2;
      if (valid) {
        const auto& count = program.types().get(signature.parameters.front());
        const auto& vector = program.types().get(signature.parameters.back());
        valid = count.kind == TypeKind::Integer && count.bitWidth == 32 &&
                count.isSigned && vector.kind == TypeKind::Pointer;
        if (valid) {
          const auto& argument = program.types().get(vector.element);
          valid = argument.kind == TypeKind::Pointer;
          if (valid) {
            const auto& character = program.types().get(argument.element);
            valid = character.kind == TypeKind::Integer &&
                    character.bitWidth == 8 && character.isSigned;
          }
        }
      }
      if (!valid) {
        sun::support::logAndThrowError(
            "Fallible 'main' must take no arguments or (argc: i32, argv: "
            "raw_ptr<raw_ptr<i8>>)",
            position);
      }
    }
    if (result.kind == TypeKind::Nominal &&
        program.declarations().get(result.declaration).getKind() ==
            DeclarationKind::Enum &&
        !hasEnumPayload(program, signature.result) && !signature.canThrow) {
      return;
    }
    bool stringResult = false;
    if (result.kind == TypeKind::Pointer ||
        result.kind == TypeKind::StaticPointer) {
      const auto& element = program.types().get(result.element);
      stringResult = element.kind == TypeKind::Integer &&
                     element.bitWidth == 8 &&
                     (result.kind == TypeKind::Pointer || !element.isSigned);
    }
    const bool native = result.kind == TypeKind::Void ||
                        (result.kind == TypeKind::Integer &&
                         result.bitWidth == 32 && result.isSigned);
    const bool primitive = native || result.kind == TypeKind::Integer ||
                           result.kind == TypeKind::Float ||
                           result.kind == TypeKind::Bool ||
                           result.kind == TypeKind::Char || stringResult;
    if (execute ? !primitive : !native) {
      sun::support::logAndThrowError(
          "Unsupported return type for 'main': '" + result.name + "'" +
              (execute ? "" : "; compiled programs require i32 or void"),
          position);
    }
    return;
  }
}

}  // namespace sun::driver
