/** @file Owns checked frontend facts and instantiated syntax for analysis. */
#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "ast/ast_fwd.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_facts.h"
#include "semantic_analysis/instantiated_syntax.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/type_registry.h"

/** Source syntax referenced only while analysis is active. */
namespace sun::ast {
class ExprAST;
}

/** Resolves source syntax into owned semantic records. */
namespace sun::semantic_analysis {

/** Owns the mutable working data for one semantic analysis session.
 * For example, resolving a variable records its frontend type and constructs
 * its semantic storage through a separate builder. Frontend facts remain
 * available until library export and other session consumers finish.
 * Published programs and editor snapshots own their data.
 */
struct SemanticAnalysisState {
  // Who is declared: the identity of every declaration in the program.
  // Declared before `types`, which is built on top of it.
  DeclarationRegistry declarationRegistry;
  /** Inferred expression types keyed by stable syntax identity. */
  ExpressionFacts expressions;
  /** Resolved signatures and captures keyed by prototype syntax identity. */
  PrototypeFacts prototypes;

  // What types exist: declared classes, interfaces and enums, and the
  // specializations of generic ones. Shared, because a nominal type can
  // outlive the code that looked it up.
  std::shared_ptr<TypeRegistry> types =
      std::make_shared<TypeRegistry>(declarationRegistry);

  /** Specializations whose frontend signatures are still being resolved. */
  std::set<DeclarationId> resolvingSpecializations;

  /** Concrete function bodies retained only while this analysis session lives.
   */
  InstantiatedSyntax<sun::ast::FunctionAST> functions;
  /** Concrete class shapes and methods retained for frontend analysis. */
  InstantiatedSyntax<sun::ast::ClassDefinitionAST> classes;

  /** Start a session with builtin types and no source declarations. */
  SemanticAnalysisState() = default;
  /** Keep the registry at a stable address for types and the builder. */
  SemanticAnalysisState(const SemanticAnalysisState &) = delete;
  /** Keep the registry at a stable address for types and the builder. */
  SemanticAnalysisState &operator=(const SemanticAnalysisState &) = delete;
};

}  // namespace sun::semantic_analysis
