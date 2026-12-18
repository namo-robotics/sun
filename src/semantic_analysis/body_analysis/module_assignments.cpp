/** Checks writes to module variables and their value conversions. */
#include <cassert>
#include <string>

#include "ast/expr_ast.h"
#include "ast/member_assignment_ast.h"
#include "semantic_analysis/body_analysis/body_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/module_path.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/error.h"
#include "types/module_type.h"
#include "types/type.h"
#include "types/type_utils.h"

using sun::types::TypePtr;

using sun::ast::ExprAST;
using sun::ast::MemberAssignmentAST;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

using sun::types::unwrapRef;

// -------------------------------------------------------------------
// Module variable assignments
// -------------------------------------------------------------------

void BodyAnalyzer::analyzeModuleGlobalAssignment(
    MemberAssignmentAST& assign, const sun::types::Type& objectType) {
  const auto& moduleType =
      static_cast<const sun::types::ModuleType&>(objectType);
  const std::string& modPath = moduleType.getModulePath();
  const std::string& memberName = assign.getMemberName();

  SymbolMatch match = ctx_.findSymbolInModule(modPath, memberName);
  if (!match) {
    logAndThrowError("Unknown member '" + memberName + "' in module '" +
                         sun::semantic_analysis::displayModulePath(modPath) +
                         "'",
                     assign.getLocation());
  }
  if (match.kind != SymbolKind::Variable || !match.variableInfo) {
    logAndThrowError(
        "Cannot assign to '" + match.display() + "': it is not a variable",
        assign.getLocation());
  }

  const VariableInfo& target = *match.variableInfo;
  // display() names the declaring module without any library-hash scope
  std::string full = target.qualifiedName.display();
  sema_.expressions().checkVariableWrite(target, full, assign.getLocation());

  // The declaration's own qualified name is the symbol codegen emitted the
  // global under, so that is what the write is pointed at
  ctx_.expressionFacts().setName(assign, target.qualifiedName);
  ctx_.expressionFacts().setTarget(assign, target.declarationId);

  TypePtr expectedType = unwrapRef(target.type);
  sema_.analyzeExpr(const_cast<ExprAST&>(*assign.getValue()), expectedType);
  sema_.expressions().checkMoveSource(*assign.getValue(), assign.getLocation());

  TypePtr rhsType = ctx_.expressionFacts().get(*(assign.getValue()));
  if (!sema_.expressions().coerceAssignmentValue(
          const_cast<ExprAST&>(*assign.getValue()), expectedType)) {
    logAndThrowError("Cannot assign value of type '" +
                         rhsType->toDisplayString() + "' to '" + full +
                         "' of type '" + expectedType->toDisplayString() + "'",
                     assign.getLocation());
  }
  sema_.builder().constructStore(assign, *assign.getValue(),
                                 target.declarationId);
}

}  // namespace sun::semantic_analysis
