#pragma once

#include <unordered_set>

#include "semantic_analysis/analysis_context.h"
#include "semantic_analysis/call_analysis/callable_signature.h"
#include "semantic_analysis/type_analysis/type_parameter.h"
#include "semantic_analysis/type_analysis/type_resolver.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/** Detect duplicate method signatures, comparing generic binders by position.
 */
class MethodSignatureSet {
  AnalysisContext& context_;
  type_analysis::TypeResolver& resolver_;
  std::vector<sun::semantic_analysis::DeclarationId> binders_;
  std::unordered_set<sun::semantic_analysis::CallableSignature,
                     sun::semantic_analysis::CallableSignatureHash>
      signatures_;

 public:
  /** Use the declaration's context to substitute generic parameter bindings. */
  MethodSignatureSet(AnalysisContext& context,
                     type_analysis::TypeResolver& types)
      : context_(context), resolver_(types) {}

  /** Return false when an equivalent source method has already been recorded.
   */
  bool insert(const sun::ast::PrototypeAST& prototype,
              const std::vector<sun::types::TypePtr>& parameters) {
    sun::semantic_analysis::CallableSignature signature{prototype.getName(),
                                                        parameters};
    AnalysisContext::ScopeSwitchGuard scope(context_, &context_.currentScope());
    const auto& binders = prototype.getTypeParameters();
    if (!binders.empty()) {
      for (size_t i = binders_.size(); i < binders.size(); ++i) {
        binders_.push_back(context_.declarationRegistry()
                               .getSourceDeclaration(prototype)
                               .getTypeParameters()
                               .at(i));
      }
      std::vector<sun::types::TypePtr> bindings;
      for (size_t i = 0; i < binders.size(); ++i) {
        bindings.push_back(sun::semantic_analysis::makeTypeParameter(
            binders[i], context_.declarationRegistry(), binders_[i]));
      }
      context_.enterTypeParamScope(prototype.getTypeParameterNames(), bindings);
      signature.parameters.clear();
      for (const auto& [name, annotation] : prototype.getArgs()) {
        signature.parameters.push_back(
            resolver_.typeAnnotationToType(annotation));
      }
    }
    return signatures_.insert(std::move(signature)).second;
  }
};

}  // namespace sun::semantic_analysis
