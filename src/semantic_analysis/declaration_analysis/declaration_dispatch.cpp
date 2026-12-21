/** Routes declaration syntax to its specialized analyzer. */
#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/using_ast.h"
#include "ast/variable_creation_ast.h"
#include "semantic_analysis/declaration_analysis/declaration_analyzer.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "types/type.h"
#include "types/type_factory.h"

using sun::ast::ASTNodeType;
using sun::ast::ExprAST;
using sun::ast::FunctionAST;
using sun::types::TypePtr;
using sun::types::Types;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {
bool DeclarationAnalyzer::tryAnalyzeDeclaration(ExprAST& expr) {
  switch (expr.getType()) {
    case ASTNodeType::VARIABLE_CREATION:
      analyzeVariableCreation(
          static_cast<sun::ast::VariableCreationAST&>(expr));
      break;

    case ASTNodeType::REFERENCE_CREATION:
      analyzeReferenceCreation(
          static_cast<sun::ast::ReferenceCreationAST&>(expr));
      break;

    case ASTNodeType::FUNCTION: {
      auto& function = static_cast<FunctionAST&>(expr);
      /** Local declarations acquire their scope when lexical traversal reaches them. */
      if (!ctx_.isAtModuleLevel()) {
        ctx_.state().prototypes.get(function.getProto()).definitionScope =
            ctx_.scope();
      }
      analyzeFunctionDefinition(function);
      break;
    }

    case ASTNodeType::MODULE:
      analyzeModuleDefinition(static_cast<sun::ast::ModuleAST&>(expr));
      break;

    case ASTNodeType::MOON_SCOPE:
      analyzeMoonScope(expr);
      break;

    case ASTNodeType::USING: {
      registerUsing(static_cast<sun::ast::UsingAST&>(expr));
      ctx_.expressionFacts().setExpressionType(expr, Types::Void());
      break;
    }

    case ASTNodeType::CLASS_DEFINITION:
      sema_.classes().analyzeClassDefinition(
          static_cast<sun::ast::ClassDefinitionAST&>(expr));
      break;

    case ASTNodeType::INTERFACE_DEFINITION:
      sema_.interfaces().analyzeInterfaceDefinition(
          static_cast<sun::ast::InterfaceDefinitionAST&>(expr));
      break;

    case ASTNodeType::ENUM_DEFINITION: {
      sema_.enums().analyzeEnumDefinition(
          static_cast<sun::ast::EnumDefinitionAST&>(expr));
      break;
    }

    case ASTNodeType::DECLARE_TYPE:
      analyzeDeclareType(static_cast<sun::ast::DeclareTypeAST&>(expr));
      break;

    default:
      return false;
  }
  return true;
}
}  // namespace sun::semantic_analysis
