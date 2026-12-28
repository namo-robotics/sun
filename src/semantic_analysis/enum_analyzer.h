/** Semantic analysis of enum definitions and uses. */

#pragma once

#include <memory>
#include <string>

#include "semantic_analysis/declaration_id.h"
#include "types/types.h"

/** Defines syntax-tree nodes and the annotations used to analyze them. */
namespace sun::ast {
class CallExprAST;
class EnumDefinitionAST;
class ExprAST;
class MatchExprAST;
class MemberAccessAST;
}  // namespace sun::ast

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

class SemanticAnalyzer;
class SemanticContext;
class GenericSpecializer;

/** Resolves written types within the semantic session. */
namespace type_analysis {
class TypeResolver;
}  // namespace type_analysis

/** Checks enum definitions, variant construction, and match patterns. */
class EnumAnalyzer {
  SemanticContext &ctx_;
  SemanticAnalyzer &sema_;
  GenericSpecializer &specializer_;
  type_analysis::TypeResolver &resolver_;

 public:
  /** Share the context and analysis helpers for this compilation. */
  EnumAnalyzer(SemanticContext &ctx, SemanticAnalyzer &sema,
               GenericSpecializer &specializer,
               type_analysis::TypeResolver &types)
      : ctx_(ctx), sema_(sema), specializer_(specializer), resolver_(types) {}

  /**
   * Enum definition analysis: validation, payload resolution, registration
   * (generic enums register as templates).
   */
  void analyzeEnumDefinition(sun::ast::EnumDefinitionAST &enumDef);
  /**
   * Call interception for EnumName.Variant(args...) on concrete and generic
   * enums; returns true when the call was an enum construction.
   */
  bool tryAnalyzeEnumConstruction(sun::ast::CallExprAST &callExpr,
                                  sun::types::TypePtr expectedType);
  /**
   * Member-access interception for generic enum unit variants (Option.None);
   * returns true when handled (type arguments taken from the expected type).
   */
  bool tryAnalyzeGenericEnumUnitVariant(sun::ast::MemberAccessAST &memberAccess,
                                        sun::types::TypePtr expectedType);
  /**
   * Match analysis on enum discriminants: variant patterns, payload bindings,
   * exhaustiveness.
   */
  void analyzeEnumMatch(sun::ast::MatchExprAST &matchExpr,
                        const std::shared_ptr<sun::types::EnumType> &enumType,
                        sun::types::TypePtr expectedType);

 private:
  /** Check enum names, duplicate tags and restrictions on payload variants.
   * For example, an enum with payloads cannot declare explicit integer values.
   * @param enumDef Source definition checked before generic registration.
   */
  void validateEnumDeclaration(const sun::ast::EnumDefinitionAST &enumDef);
  /** Resolve concrete payload annotations after nominal types are registered.
   * For example, a payload can name a class declared later in the source block.
   * @param enumDef Source definition supplying payload annotations.
   * @param enumType Selected type receiving each variant's checked payload
   * types.
   */
  void resolveEnumPayloads(
      const sun::ast::EnumDefinitionAST &enumDef,
      const std::shared_ptr<sun::types::EnumType> &enumType);
  /**
   * The enum name an expression spells, bare ("E") or through its module
   * path ("a.b.E"); empty when it is not such a path or a local variable
   * shadows its head.
   */
  std::string enumPathOf(const sun::ast::ExprAST &object);
  /**
   * Check a concrete enum variant construction, EnumName.Variant(args...),
   * against the payload the variant declares.
   */
  void analyzeEnumVariantConstruction(
      sun::ast::CallExprAST &callExpr, sun::ast::MemberAccessAST &memberAccess,
      const std::shared_ptr<sun::types::EnumType> &enumType);
  /**
   * Option.Some(42): infer type arguments from payload args (falling back to
   * the expected type), instantiate, then check like a concrete construction.
   */
  void analyzeGenericEnumConstruction(sun::ast::CallExprAST &callExpr,
                                      sun::ast::MemberAccessAST &memberAccess,
                                      const std::string &genericName,
                                      DeclarationId templateDeclaration,
                                      sun::types::TypePtr expectedType);
};

}  // namespace sun::semantic_analysis
