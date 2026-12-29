#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"

/** Registers module scopes, type names, and generic templates before
 * resolution. */
#include <vector>

#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/passes/type_registration_pass.h"
#include "support/error.h"
#include "types/type_factory.h"

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ClassDefinitionAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::FunctionAST;
using sun::ast::ModuleAST;
using sun::ast::MoonScopeAST;
using sun::types::Types;

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {

void TypeRegistrationPass::run(BlockExprAST& block) {
  if (!ctx_.isAtModuleLevel()) {
    return;
  }

  const auto sourceFileId = block.getType() == ASTNodeType::SOURCE_FILE
                                ? block.getSourceFileId()
                                : 0;
  if (sourceFileId) {
    ctx_.currentScope().getOrCreateFileScope(sourceFileId);
  }
  AnalysisContext::SourceFileGuard fileScope(ctx_, sourceFileId);
  for (const auto& expr : block.getBody()) {
    if (expr->getType() == ASTNodeType::SOURCE_FILE) {
      run(static_cast<BlockExprAST&>(*expr));
      continue;
    }
    const auto file = expr->getSourceFileId();
    if (file && file != ctx_.currentScope().getSourceFileId()) {
      ctx_.currentScope().getOrCreateFileScope(file);
    }
    AnalysisContext::SourceFileGuard sourceFile(ctx_, file);
    if (const auto id = ctx_.declarationRegistry().getDeclarationId(*expr)) {
      ctx_.state().registerDeclarationDefinitionScope(id, &ctx_.currentScope());
    }
    switch (expr->getType()) {
      case ASTNodeType::DECLARE_TYPE: {
        auto& declaration = static_cast<sun::ast::DeclareTypeAST&>(*expr);
        if (declaration.hasAlias()) {
          ctx_.currentScope().registerTypeAliasDeclaration(
              declaration.getAliasName(),
              ctx_.declarationRegistry().getDeclarationId(declaration),
              declaration.getLocation());
        }
        break;
      }
      case ASTNodeType::ENUM_DEFINITION: {
        auto& enumDef = static_cast<EnumDefinitionAST&>(*expr);
        ctx_.currentScope().registerTypeDeclaration(
            enumDef.getName(),
            ctx_.declarationRegistry().getDeclarationId(enumDef), "enum",
            enumDef.getLocation());
        if (enumDef.isGeneric()) {
          break;
        }
        if (ctx_.lookupEnum(enumDef.getName())) {
          break;
        }
        auto enumType = ctx_.types()->getEnum(
            ctx_.declarationRegistry().getDeclarationId(enumDef),
            ctx_.expressionFacts().name(enumDef));
        for (const auto& variant : enumDef.getVariants()) {
          enumType->addVariant(
              variant.name, variant.value,
              ctx_.declarationRegistry().getDeclarationId(variant.declaration));
        }
        enumType->setBaseName(enumDef.getName());
        enumType->setUnderlyingType(
            Types::fromString(enumDef.getUnderlyingTypeName()));
        enumType->setVisibility(enumDef.getVisibility());
        enumType->setQualifiedName(ctx_.expressionFacts().name(enumDef));
        break;
      }
      case ASTNodeType::INTERFACE_DEFINITION: {
        auto& interfaceDef =
            static_cast<sun::ast::InterfaceDefinitionAST&>(*expr);
        ctx_.currentScope().registerTypeDeclaration(
            interfaceDef.getName(),
            ctx_.declarationRegistry().getDeclarationId(interfaceDef),
            "interface", interfaceDef.getLocation());
        if (ctx_.lookupInterface(interfaceDef.getName())) {
          break;
        }
        if (!interfaceDef.isGeneric()) {
          QualifiedName qualifiedInterface =
              ctx_.expressionFacts().name(interfaceDef);
          std::string interfaceName = qualifiedInterface.lookupName();
          auto interfaceType = ctx_.types()->getInterface(
              ctx_.declarationRegistry().getDeclarationId(interfaceDef),
              qualifiedInterface);
          if (interfaceName != interfaceDef.getName()) {
            interfaceType->setBaseName(interfaceDef.getName());
          }
          interfaceType->setVisibility(interfaceDef.getVisibility());
          interfaceType->setQualifiedName(qualifiedInterface);
        }
        break;
      }
      case ASTNodeType::CLASS_DEFINITION: {
        auto& classDef = static_cast<ClassDefinitionAST&>(*expr);
        if (classDef.isPartial()) {
          break;
        }
        ctx_.currentScope().registerTypeDeclaration(
            classDef.getName(),
            ctx_.declarationRegistry().getDeclarationId(classDef), "class",
            classDef.getLocation());
        if (ctx_.lookupClass(classDef.getName())) {
          break;
        }
        QualifiedName qualifiedClass = ctx_.expressionFacts().name(classDef);
        if (!classDef.isGeneric()) {
          auto classType = ctx_.types()->bindClassName(
              ctx_.declarationRegistry().getDeclarationId(classDef),
              qualifiedClass);
          classType->setException(classDef.isException());
          classType->setPacked(classDef.isPacked());
          classType->setAlignment(classDef.getAlignment());
          classType->setVisibility(classDef.getVisibility());
        }
        break;
      }
      case ASTNodeType::FUNCTION: {
        auto& function = static_cast<FunctionAST&>(*expr);
        const auto& prototype = function.getProto();
        if (!prototype.getName().empty() &&
            ctx_.state().isTemplate(prototype)) {
          ctx_.currentScope().declareGenericFunction(
              prototype.getName(),
              ctx_.declarationRegistry().getDeclarationId(function),
              function.getLocation());
        }
        break;
      }
      case ASTNodeType::MODULE: {
        auto& module = static_cast<ModuleAST&>(*expr);
        ctx_.enterScope(ctx_.currentScope().declareModule(
            module, ctx_.expressionFacts().name(module),
            ctx_.declarationRegistry().getDeclarationId(module)));
        run(const_cast<BlockExprAST&>(module.getBody()));
        ctx_.exitScope();
        break;
      }
      case ASTNodeType::MOON_SCOPE: {
        auto& moonScope = static_cast<MoonScopeAST&>(*expr);
        if (!moonScope.isOwnBundle()) {
          break;
        }
        const std::string& contentHash = moonScope.getContentHash();
        if (!contentHash.empty()) {
          ctx_.enterOrCreateModuleScope(contentHash);
        }
        run(const_cast<BlockExprAST&>(moonScope.getBody()));
        if (!contentHash.empty()) {
          ctx_.exitScope();
        }
        break;
      }
      default:
        break;
    }
  }
}

void TypeRegistrationPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports) {
  for (auto* moon : imports) {
    const auto file = moon->getSourceFileId();
    if (file && file != ctx_.currentScope().getSourceFileId()) {
      ctx_.currentScope().getOrCreateFileScope(file);
    }
    AnalysisContext::SourceFileGuard sourceFile(ctx_, file);
    if (!moon->getContentHash().empty()) {
      ctx_.enterOrCreateModuleScope(moon->getContentHash());
      ctx_.currentScope().isEmbeddedDependency = moon->isEmbeddedDependency();
    }
    run(const_cast<sun::ast::BlockExprAST&>(moon->getBody()));
  }
}

}  // namespace sun::semantic_analysis::passes
