#include "ast/ast_common.h"
#include "ast/compound_assignment_ast.h"
#include "ast/expr_ast.h"
#include "ast/index_ast.h"
#include "ast/indexed_assignment_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/variable_assignment_ast.h"
#include "ast/variable_reference_ast.h"
#include "semantic_analysis/body_analysis/body_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/prototype_facts.h"
#include "types/class_type.h"
#include "types/reference_type.h"
#include "types/type.h"
#include "types/type_cast.h"
/** Checks analysis statements within the semantic session. */

#include "semantic_analysis/expression_analysis/expression_properties.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"
#include "types/type_factory.h"
#include "types/type_utils.h"

using sun::types::ClassType;
using sun::types::TypePtr;
using sun::types::Types;

using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using sun::support::logAndThrowError;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

using sun::types::unwrapRef;

void BodyAnalyzer::analyzeVariableAssignment(
    sun::ast::VariableAssignmentAST& varAssign) {
  const auto* varInfo = resolveVariableAssignmentTarget(varAssign);
  const auto expectedTargetType =
      assignmentValueType(varInfo, varAssign.getLocation());

  // Analyze the value expression with expected type
  sema_.analyzeExpr(const_cast<ExprAST&>(*varAssign.getValue()),
                    expectedTargetType);
  TypePtr rhsType = ctx_.expressionFacts().get(*(varAssign.getValue()));
  sema_.expressions().checkMoveSource(*varAssign.getValue(),
                                      varAssign.getLocation());

  if (varInfo) {
    // Check type compatibility for interface polymorphism
    if (!sema_.expressions().coerceAssignmentValue(
            const_cast<ExprAST&>(*varAssign.getValue()), expectedTargetType)) {
      logAndThrowError("Cannot assign value of type '" +
                           rhsType->toDisplayString() + "' to variable '" +
                           varAssign.getName() + "' of type '" +
                           varInfo->type->toDisplayString() + "'",
                       varAssign.getLocation());
    }
    ctx_.expressionFacts().setExpressionType(varAssign, varInfo->type);
  } else {
    ctx_.expressionFacts().setExpressionType(
        varAssign,
        requireResolvedType(ctx_.expressionFacts(), *varAssign.getValue()));
  }
  sema_.builder().constructAssignment(
      varAssign, varInfo ? varInfo->declarationId : DeclarationId{});
}

const VariableInfo* BodyAnalyzer::resolveVariableAssignmentTarget(
    sun::ast::VariableAssignmentAST& varAssign) {
  // Look up the variable's type first for expected type propagation
  sema_.declarations().ensureGlobalAnalyzed(varAssign.getName());
  VariableInfo* varInfo =
      ctx_.currentScope().lookupVariable(varAssign.getName());
  if (varInfo) {
    if (varInfo->isCatchBinding) {
      logAndThrowError(
          "A catch binding cannot be replaced; assign individual payload "
          "fields",
          varAssign.getLocation());
    }
    ctx_.expressionFacts().setTarget(varAssign, varInfo->declarationId);
  }
  // A module-level global is emitted using its declaration ID; record it so
  // codegen can find the symbol (locals keep the name as written).
  if (varInfo && varInfo->isGlobal) {
    ctx_.expressionFacts().setName(
        varAssign, ctx_.resolveNameWithUsings(varAssign.getName()));
  }
  if (varInfo) {
    sema_.expressions().checkVariableWrite(*varInfo, varAssign.getName(),
                                           varAssign.getLocation());
  }
  return varInfo;
}

TypePtr BodyAnalyzer::assignmentValueType(
    const VariableInfo* varInfo, const sun::support::SourceLocation& location) {
  TypePtr expectedTargetType = nullptr;
  if (varInfo) {
    expectedTargetType = varInfo->type;
    // For reference types, the target is the referenced type
    if (expectedTargetType && expectedTargetType->isReference()) {
      auto* refType =
          static_cast<sun::types::ReferenceType*>(expectedTargetType.get());
      expectedTargetType = refType->getReferencedType();
      if (expectedTargetType && expectedTargetType->isInterface()) {
        logAndThrowError("Cannot assign through a borrowed interface view",
                         location);
      }
    }
  }

  return expectedTargetType;
}

void BodyAnalyzer::analyzeCompoundAssignment(
    sun::ast::CompoundAssignmentAST& compound) {
  DeclarationId indexedSetter;
  // By-value captures are immutable (mirror VARIABLE_ASSIGNMENT)
  if (compound.getTarget()->getType() == ASTNodeType::VARIABLE_REFERENCE) {
    const auto& varRef = static_cast<const sun::ast::VariableReferenceAST&>(
        *compound.getTarget());
    VariableInfo* varInfo =
        ctx_.currentScope().lookupVariable(varRef.getName());
    if (varInfo) {
      sema_.expressions().checkCaptureWrite(*varInfo, varRef.getName(),
                                            compound.getLocation());
    }
  }

  // Analyze the target as a read: gives the whole target subtree
  // resolved types (codegen signedness depends on them)
  sema_.analyzeExpr(const_cast<ExprAST&>(*compound.getTarget()));
  sema_.expressions().requireMutablePlace(*compound.getTarget(), "assign to",
                                          compound.getLocation());
  TypePtr targetType = sun::types::unwrapRef(
      ctx_.expressionFacts().get(*(compound.getTarget())));
  if (compound.getTarget()->getType() == ASTNodeType::INDEX) {
    const auto& index =
        static_cast<const sun::ast::IndexAST&>(*compound.getTarget());
    auto receiver =
        sun::types::unwrapRef(ctx_.expressionFacts().get(*(index.getTarget())));
    if (const auto* cls = sun::types::tryGetType<ClassType>(receiver)) {
      const auto* method =
          ctx_.accessibleMethod(*cls, "__setindex__", compound.getLocation());
      if (!method) {
        logAndThrowError("Class does not implement __setindex__ for assignment",
                         compound.getLocation());
      }
      sema_.expressions().checkUnsafeCall(method->isUnsafe, "__setindex__",
                                          compound.getLocation());
      ctx_.expressionFacts().setTarget(compound, method->declarationId);
      indexedSetter = method->declarationId;
    }
  }

  // Analyze the value with the target's type as expected
  sema_.analyzeExpr(const_cast<ExprAST&>(*compound.getValue()), targetType);
  TypePtr rhsType = ctx_.expressionFacts().get(*(compound.getValue()));

  if (!sema_.expressions().coerceAssignmentValue(
          const_cast<ExprAST&>(*compound.getValue()), targetType)) {
    logAndThrowError("Cannot apply '" + compound.getOp().text +
                         "' with value of type '" + rhsType->toDisplayString() +
                         "' to target of type '" +
                         targetType->toDisplayString() + "'",
                     compound.getLocation());
  }

  sema_.expressions().checkNumericOperands(
      *compound.getTarget(), *compound.getValue(), compound.binaryOpKind(),
      compound.getLocation());
  sema_.expressions().checkIntegerDivision(
      *compound.getTarget(), *compound.getValue(), compound.getOp().kind,
      compound.getLocation());

  // Compound assignment is a statement; codegen returns the stored value
  ctx_.expressionFacts().setExpressionType(compound, Types::Void());
  sema_.builder().constructAssignment(
      compound, ctx_.expressionFacts().target(*(compound.getTarget())),
      indexedSetter);
}

void BodyAnalyzer::analyzeMemberAssignment(
    sun::ast::MemberAssignmentAST& memberAssign) {
  // Analyze the object first so the field type can flow into the value
  // as the expected type (e.g. `this.value = Option.None;`)
  sema_.analyzeExpr(const_cast<ExprAST&>(*memberAssign.getObject()));
  sema_.expressions().requireMutablePlace(
      *memberAssign.getObject(),
      "assign to field '" + memberAssign.getMemberName() + "' of",
      memberAssign.getLocation());

  TypePtr objectType = ctx_.expressionFacts().get(*(memberAssign.getObject()));
  objectType = unwrapRef(objectType);

  // mod.global = value: a write to a module-level variable, not a field
  if (objectType && objectType->isModule()) {
    analyzeModuleGlobalAssignment(memberAssign, *objectType);
    ctx_.expressionFacts().setExpressionType(memberAssign, Types::Void());
    return;
  }

  if (objectType && objectType->isRawPointer()) {
    if (!ctx_.isInUnsafeBlock()) {
      logAndThrowError(
          "Dereferencing 'raw_ptr' can only be done in an unsafe block",
          memberAssign.getLocation());
    }
    objectType = static_cast<const sun::types::RawPointerType&>(*objectType)
                     .getPointeeType();
  } else if (objectType && objectType->isStaticPointer()) {
    objectType = static_cast<const sun::types::StaticPointerType&>(*objectType)
                     .getPointeeType();
  }

  TypePtr expectedFieldType;
  if (objectType && objectType->isClass()) {
    auto* classType = static_cast<ClassType*>(objectType.get());
    if (const sun::types::ClassField* field =
            ctx_.accessibleField(*classType, memberAssign.getMemberName(),
                                 memberAssign.getLocation())) {
      ctx_.expressionFacts().setTarget(memberAssign, field->declarationId);
      expectedFieldType = field->type;
    }
  }
  sema_.analyzeExpr(const_cast<ExprAST&>(*memberAssign.getValue()),
                    expectedFieldType);
  sema_.expressions().checkMoveSource(*memberAssign.getValue(),
                                      memberAssign.getLocation());

  if (objectType && objectType->isClass()) {
    auto* classType = static_cast<ClassType*>(objectType.get());
    const sun::types::ClassField* field =
        classType->getField(memberAssign.getMemberName());
    if (field) {
      TypePtr rhsType = ctx_.expressionFacts().get(*(memberAssign.getValue()));
      TypePtr fieldType = field->type;

      if (!sema_.expressions().coerceAssignmentValue(
              const_cast<ExprAST&>(*memberAssign.getValue()), fieldType)) {
        logAndThrowError("Cannot assign value of type '" +
                             rhsType->toDisplayString() + "' to field '" +
                             memberAssign.getMemberName() + "' of type '" +
                             fieldType->toDisplayString() + "'",
                         memberAssign.getLocation());
      }
    }
  }

  ctx_.expressionFacts().setExpressionType(memberAssign, Types::Void());
  if (objectType && objectType->isClass()) {
    const auto* field = static_cast<const ClassType&>(*objectType)
                            .getField(memberAssign.getMemberName());
    if (field) {
      sema_.builder().constructFieldStore(memberAssign, *field);
    }
  }
}

void BodyAnalyzer::analyzeIndexedAssignment(
    sun::ast::IndexedAssignmentAST& assignment) {
  DeclarationId indexedSetter;
  sema_.analyzeExpr(const_cast<ExprAST&>(*assignment.getTarget()));
  sema_.expressions().requireMutablePlace(*assignment.getTarget(),
                                          "assign to an element of",
                                          assignment.getLocation());
  sema_.analyzeExpr(const_cast<ExprAST&>(*assignment.getValue()));
  sema_.expressions().checkMoveSource(*assignment.getValue(),
                                      assignment.getLocation());

  // Retain the setter selected for a class indexed assignment.
  if (assignment.getTarget()->getType() == ASTNodeType::INDEX) {
    const auto& idx =
        static_cast<const sun::ast::IndexAST&>(*assignment.getTarget());
    TypePtr objType = unwrapRef(ctx_.expressionFacts().get(*(idx.getTarget())));
    if (objType && objType->isClass()) {
      const auto* method =
          ctx_.accessibleMethod(static_cast<const ClassType&>(*objType),
                                "__setindex__", assignment.getLocation());
      if (!method) {
        logAndThrowError("Class does not implement __setindex__ for assignment",
                         assignment.getLocation());
      }
      ctx_.expressionFacts().setTarget(assignment, method->declarationId);
      indexedSetter = method->declarationId;
      sema_.expressions().checkUnsafeCall(method->isUnsafe, "__setindex__",
                                          assignment.getLocation());
    }
  }

  // Get the element type from the target (what we're assigning to)
  TypePtr elementType = ctx_.expressionFacts().get(*(assignment.getTarget()));
  ExprAST* valueExpr = const_cast<ExprAST*>(assignment.getValue());

  // Try to coerce integer literal to target type (throws if doesn't fit)
  sema_.expressions().coerceIntegerLiteral(valueExpr, elementType,
                                           /*throwOnFail=*/true);

  ctx_.expressionFacts().setExpressionType(
      assignment,
      requireResolvedType(ctx_.expressionFacts(), *assignment.getValue()));
  sema_.builder().constructIndexedAssignment(assignment, indexedSetter);
}

}  // namespace sun::semantic_analysis
