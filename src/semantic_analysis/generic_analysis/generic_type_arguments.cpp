/** Prepares generic deduction inputs and reports contextual failures. */
#include "semantic_analysis/generic_analysis/generic_type_arguments.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ast/ast_common.h"
#include "ast/prototype_ast.h"
#include "ast/type_annotation.h"
#include "semantic_analysis/semantic_scope.h"
#include "semantic_analysis/type_analysis/generic_type_arguments.h"
#include "semantic_analysis/type_analysis/type_inferer.h"
#include "support/error.h"
#include "support/source_location.h"
#include "types/class_type.h"
#include "types/type.h"

/** Semantic adapters for generic argument deduction. */
namespace sun::semantic_analysis {
using sun::support::logAndThrowError;
using sun::types::ClassMethod;
using sun::types::TypePtr;

/** Attach the call's name and location to an unsuccessful deduction. */
static std::vector<TypePtr> requireArguments(
    sun::semantic_analysis::type_analysis::InferenceResult<std::vector<TypePtr>>
        result,
    const std::string& what, const std::string& displayName,
    std::optional<sun::support::SourceLocation> loc) {
  if (auto* arguments = std::get_if<std::vector<TypePtr>>(&result)) {
    return std::move(*arguments);
  }
  const auto& failure =
      std::get<sun::semantic_analysis::type_analysis::InferenceFailure>(result);
  sun::support::logAndThrowError(
      "Cannot infer type argument '" + failure.parameter + "' of " + what +
          " '" + displayName +
          "' from the arguments. Give it explicitly, e.g. " + displayName +
          "<i32>(...).",
      loc);
}

std::vector<TypePtr> resolveGenericTypeArguments(
    const GenericFunctionInfo& genericInfo,
    const std::vector<TypePtr>& argTypes, const std::string& displayName,
    std::optional<sun::support::SourceLocation> loc,
    const std::vector<TypePtr>& explicitTypeArgs) {
  std::vector<sun::ast::TypeAnnotation> shapes;
  for (const auto& parameter : genericInfo.params) {
    shapes.push_back(parameter.second);
  }
  return requireArguments(
      sun::semantic_analysis::type_analysis::inferTypeArguments(
          sun::ast::typeParameterNames(genericInfo.typeParameters), shapes,
          argTypes, explicitTypeArgs),
      "generic function", displayName, loc);
}

std::vector<TypePtr> resolveMethodTypeArguments(
    const ClassMethod& method, const std::vector<TypePtr>& argTypes,
    const std::string& displayName,
    std::optional<sun::support::SourceLocation> loc,
    const std::vector<TypePtr>& explicitTypeArgs) {
  return requireArguments(
      sun::semantic_analysis::type_analysis::inferTypeArguments(
          method.typeParameters, method.paramTypes, argTypes, explicitTypeArgs),
      "generic method", displayName, loc);
}

/** Everything after the fixed parameters belongs to the pack. */
std::optional<std::vector<TypePtr>> splitPackArgTypes(
    const sun::ast::PrototypeAST& proto, const std::vector<TypePtr>& argTypes,
    const std::string& displayName,
    std::optional<sun::support::SourceLocation> loc) {
  if (!proto.hasVariadicParam()) {
    return std::nullopt;
  }

  const size_t fixed = proto.getArgs().size();
  if (argTypes.size() < fixed) {
    logAndThrowError("'" + displayName + "' expects at least " +
                         std::to_string(fixed) +
                         (fixed == 1 ? " argument, got " : " arguments, got ") +
                         std::to_string(argTypes.size()),
                     loc);
  }
  return std::vector<TypePtr>(argTypes.begin() + fixed, argTypes.end());
}

}  // namespace sun::semantic_analysis
