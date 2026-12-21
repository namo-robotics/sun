/** Routes value expressions to checking and resolution helpers. */
#include <vector>

#include "ast/array_literal_ast.h"
#include "ast/ast_common.h"
#include "ast/binary_expr_ast.h"
#include "ast/bool_literal_ast.h"
#include "ast/call_expr_ast.h"
#include "ast/expr_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/index_ast.h"
#include "ast/lambda_ast.h"
#include "ast/member_access_ast.h"
#include "ast/null_literal_ast.h"
#include "ast/qualified_name_ast.h"
#include "ast/string_literal_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/ternary_expr_ast.h"
#include "ast/unary_expr_ast.h"
#include "ast/variable_reference_ast.h"
#include "semantic_analysis/call_analysis/call_analyzer.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/expression_analysis/expression_analyzer.h"
#include "semantic_analysis/prototype_facts.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/error.h"
#include "types/argument_compatibility.h"
#include "types/function_type.h"
#include "types/type.h"
#include "types/type_factory.h"

using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using sun::ast::IndexAST;
using sun::ast::MemberAccessAST;
using sun::ast::TernaryExprAST;
using sun::support::logAndThrowError;
using sun::types::isAssignableTo;
using sun::types::TypePtr;
using sun::types::Types;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
void ExpressionAnalyzer::analyzeExpression(ExprAST& expr,
                                           TypePtr expectedType) {
  switch (expr.getType()) {
    case ASTNodeType::NUMBER:
      analyzeNumberLiteral(expr, expectedType);
      break;

    case ASTNodeType::CHAR_LITERAL: {
      // 'a' is always a char and b'a' is always a u8; neither takes its type
      // from context the way an integer literal does.
      ctx_.expressionFacts().setExpressionType(
          expr, static_cast<const sun::ast::CharLiteralAST&>(expr).isByte()
                    ? Types::UInt8()
                    : Types::Char());
      sema_.builder().constructValue(
          static_cast<const sun::ast::CharLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::STRING_LITERAL: {
      ctx_.expressionFacts().setExpressionType(expr, Types::String());
      sema_.builder().constructValue(
          static_cast<const sun::ast::StringLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::BOOL_LITERAL: {
      ctx_.expressionFacts().setExpressionType(expr, Types::Bool());
      sema_.builder().constructValue(
          static_cast<const sun::ast::BoolLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::NULL_LITERAL: {
      ctx_.expressionFacts().setExpressionType(expr, Types::NullPointer());
      sema_.builder().constructValue(
          static_cast<const sun::ast::NullLiteralAST&>(expr));
      break;
    }

    case ASTNodeType::STRUCT_LITERAL: {
      analyzeStructLiteral(static_cast<sun::ast::StructLiteralAST&>(expr),
                           expectedType);
      break;
    }

    case ASTNodeType::ARRAY_LITERAL:
      analyzeArrayLiteral(static_cast<sun::ast::ArrayLiteralAST&>(expr),
                          expectedType);
      break;

    case ASTNodeType::INDEX:
      analyzeIndexExpr(static_cast<IndexAST&>(expr));
      break;

    case ASTNodeType::SLICE:
      analyzeSliceExpr(expr);
      break;

    case ASTNodeType::VARIABLE_REFERENCE: {
      if (expr.getModuleDeclaration()) {
        ctx_.expressionFacts().setExpressionType(expr,
                                                 resolveModuleReference(expr));
        break;
      }
      auto& varRef = static_cast<sun::ast::VariableReferenceAST&>(expr);
      sema_.declarations().ensureGlobalAnalyzed(varRef.getName());

      // An expected function-pointer type selects one overload without
      // changing ordinary call-site overload resolution.
      if (expectedType && expectedType->isFunction() &&
          !ctx_.currentScope().lookupVariable(varRef.getName())) {
        sun::semantic_analysis::QualifiedName resolved =
            ctx_.resolveNameWithUsings(varRef.getName());
        const auto overloads = ctx_.getAllFunctions(resolved.baseName);
        std::vector<FunctionInfo> matches;
        for (const auto& candidate : overloads) {
          auto candidateType =
              Types::Function(candidate.returnType, candidate.paramTypes,
                              candidate.canThrow, candidate.isCExtern);
          if (isAssignableTo(candidateType, expectedType)) {
            matches.push_back(candidate);
          }
        }
        if (matches.size() == 1) {
          const FunctionInfo& match = matches.front();
          ctx_.expressionFacts().setExpressionType(
              expr, Types::Function(match.returnType, match.paramTypes,
                                    match.canThrow, match.isCExtern));
          ctx_.expressionFacts().setName(varRef, match.qualifiedName);
          ctx_.expressionFacts().setTarget(varRef, match.declarationId);
          sema_.builder().constructRead(varRef, match.declarationId);
          break;
        }
        if (matches.empty()) {
          if (const auto* generic =
                  ctx_.lookupGenericFunction(resolved.baseName);
              generic && !generic->intrinsicPrototype) {
            ctx_.expressionFacts().setName(
                varRef, sema_.calls().resolveGenericFunctionValue(
                            varRef, *generic,
                            static_cast<const sun::types::FunctionType&>(
                                *expectedType)));
            break;
          }
        }
        if (!overloads.empty()) {
          logAndThrowError("No overload of '" + varRef.getName() +
                               "' matches expected type '" +
                               expectedType->toDisplayString() + "'",
                           varRef.getLocation());
        }
      }

      ctx_.expressionFacts().setExpressionType(
          expr, resolveVariableReferenceType(varRef));
      sun::semantic_analysis::QualifiedName resolved =
          ctx_.resolveNameWithUsings(varRef.getName());
      ctx_.expressionFacts().setName(varRef, resolved);
      if (VariableInfo* info =
              ctx_.currentScope().lookupVariable(varRef.getName())) {
        ctx_.expressionFacts().setTarget(varRef, info->declarationId);
        checkExternVariableAccessAllowed(*info, resolved.display(),
                                         varRef.getLocation());
        sema_.builder().constructRead(varRef, info->declarationId);
      }
      break;
    }

    case ASTNodeType::LAMBDA:
      analyzeLambdaExpr(static_cast<sun::ast::LambdaAST&>(expr));
      break;

    case ASTNodeType::TERNARY:
      analyzeTernaryExpr(static_cast<TernaryExprAST&>(expr), expectedType);
      break;

    case ASTNodeType::BINARY:
      analyzeBinaryExpr(static_cast<sun::ast::BinaryExprAST&>(expr),
                        expectedType);
      break;

    case ASTNodeType::UNARY:
      analyzeUnaryExpr(static_cast<sun::ast::UnaryExprAST&>(expr));
      break;

    case ASTNodeType::CALL: {
      auto& callExpr = static_cast<sun::ast::CallExprAST&>(expr);
      sema_.calls().analyzeCall(callExpr, expectedType);
      break;
    }

    case ASTNodeType::QUALIFIED_NAME:
      if (expr.getModuleDeclaration()) {
        ctx_.expressionFacts().setExpressionType(expr,
                                                 resolveModuleReference(expr));
      } else {
        analyzeQualifiedName(static_cast<sun::ast::QualifiedNameAST&>(expr));
      }
      break;

    case ASTNodeType::THIS: {
      ctx_.expressionFacts().setExpressionType(
          expr,
          ctx_.getCurrentClass() ? ctx_.getCurrentClass() : Types::Void());
      if (const auto* receiver = ctx_.currentScope().lookupVariable("this")) {
        sema_.builder().constructRead(expr, receiver->declarationId);
      }
      break;
    }

    case ASTNodeType::MEMBER_ACCESS:
      if (expr.getModuleDeclaration()) {
        ctx_.expressionFacts().setExpressionType(expr,
                                                 resolveModuleReference(expr));
      } else {
        analyzeMemberAccess(static_cast<MemberAccessAST&>(expr), expectedType);
      }
      break;

    case ASTNodeType::GENERIC_CALL:
      sema_.calls().analyzeGenericCall(
          static_cast<sun::ast::GenericCallAST&>(expr));
      break;

    case ASTNodeType::PACK_EXPANSION: {
      // Pack expansion is handled at codegen time
      // Just set the resolved type for now
      ctx_.expressionFacts().setExpressionType(expr, Types::Void());
      break;
    }

    default:
      break;
  }
}
}  // namespace sun::semantic_analysis
