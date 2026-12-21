#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/passes/import_traversal.h"

/** Registers module scopes, type names, and generic templates before
 * resolution. */
#include <vector>

#include "semantic_analysis/passes/type_registration_pass.h"
#include "semantic_analysis/semantic_scope.h"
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

  for (const auto& expr : block.getBody()) {
    SemanticContext::SourceFileGuard sourceFile(ctx_, expr->getSourceFileId());
    switch (expr->getType()) {
      case ASTNodeType::DECLARE_TYPE: {
        auto& declaration = static_cast<sun::ast::DeclareTypeAST&>(*expr);
        if (declaration.hasAlias()) {
          auto [entry, inserted] =
              ctx_.currentScope().typeAliasDeclarations.emplace(
                  declaration.getAliasName(), &declaration);
          if (!inserted && entry->second != &declaration) {
            sun::support::logAndThrowError(
                "Type alias '" + declaration.getAliasName() +
                    "' is already defined in this scope",
                declaration.getLocation());
          }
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
          if (!ctx_.scope()->findGenericEnum(enumDef.getName())) {
            ctx_.currentScope().declareGenericEnum(
                enumDef.getName(),
                {&enumDef,
                 enumDef.getTypeParameters(),
                 ctx_.expressionFacts().name(enumDef),
                 {},
                 ctx_.declarationRegistry().getDeclarationId(enumDef)});
          }
          break;
        }
        if (ctx_.lookupEnum(enumDef.getName())) {
          break;
        }
        auto enumType = ctx_.types()->getEnum(
            ctx_.declarationRegistry().getDeclarationId(enumDef),
            ctx_.expressionFacts().name(enumDef));
        for (const auto& variant : enumDef.getVariants()) {
          enumType->addVariant(variant.name, variant.value,
                               ctx_.declarationRegistry()
                                   .getDeclarationIdentity(variant.declaration)
                                   .id);
        }
        enumType->setBaseName(enumDef.getName());
        enumType->setUnderlyingType(
            Types::fromString(enumDef.getUnderlyingTypeName()));
        enumType->setVisibility(enumDef.getVisibility());
        enumType->setQualifiedName(ctx_.expressionFacts().name(enumDef));
        ctx_.currentScope().declareEnum(enumDef.getName(), enumType);
        break;
      }
      case ASTNodeType::INTERFACE_DEFINITION: {
        auto& interfaceDef =
            static_cast<sun::ast::InterfaceDefinitionAST&>(*expr);
        ctx_.currentScope().registerTypeDeclaration(
            interfaceDef.getName(),
            ctx_.declarationRegistry().getDeclarationId(interfaceDef),
            "interface", interfaceDef.getLocation());
        ctx_.interfaceDefinitions.emplace(
            ctx_.declarationRegistry().getDeclarationId(interfaceDef),
            SemanticContext::InterfaceDefinition{&interfaceDef, ctx_.scope()});
        if (ctx_.lookupInterface(interfaceDef.getName())) {
          break;
        }
        if (interfaceDef.isGeneric()) {
          if (!ctx_.lookupGenericInterface(interfaceDef.getName())) {
            GenericInterfaceInfo info;
            info.declarationId =
                ctx_.declarationRegistry().getDeclarationId(interfaceDef);
            info.AST = &interfaceDef;
            info.typeParameters = interfaceDef.getTypeParameters();
            info.qualifiedName = ctx_.expressionFacts().name(interfaceDef);
            ctx_.currentScope().declareGenericInterface(interfaceDef.getName(),
                                                        info);
          }
        } else {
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
          ctx_.currentScope().declareInterface(interfaceDef.getName(),
                                               interfaceType);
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
        if (classDef.isGeneric() || classDef.hasGenericMethods()) {
          GenericClassInfo genericInfo;
          genericInfo.declarationId =
              ctx_.declarationRegistry().getDeclarationId(classDef);
          genericInfo.AST = &classDef;
          genericInfo.typeParameters = classDef.getTypeParameters();
          genericInfo.definitionScope = ctx_.scope()->shared_from_this();
          genericInfo.qualifiedName = qualifiedClass;
          ctx_.currentScope().declareGenericClass(classDef.getName(),
                                                  genericInfo);
        }
        if (!classDef.isGeneric()) {
          ctx_.classDefinitions.emplace(
              ctx_.declarationRegistry().getDeclarationId(classDef),
              SemanticContext::ClassDefinition{&classDef, ctx_.scope()});
          auto classType = ctx_.types()->getClass(
              ctx_.declarationRegistry().getDeclarationId(classDef),
              qualifiedClass);
          classType->setException(classDef.isException());
          classType->setPacked(classDef.isPacked());
          classType->setAlignment(classDef.getAlignment());
          classType->setVisibility(classDef.getVisibility());
          ctx_.currentScope().declareClass(classDef.getName(), classType);
        }
        break;
      }
      case ASTNodeType::FUNCTION: {
        auto& function = static_cast<FunctionAST&>(*expr);
        const auto& prototype = function.getProto();
        ctx_.state().prototypes.get(prototype).definitionScope = ctx_.scope();
        if (!prototype.getName().empty() &&
            ctx_.state().prototypes.isTemplate(prototype)) {
          ctx_.currentScope().declareGenericFunction(
              function, ctx_.expressionFacts().name(function.getProto()),
              ctx_.declarationRegistry().getDeclarationId(function));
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
          ctx_.enterModuleScope(contentHash);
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
  forEachImportedBody(imports, ctx_,
                      [this](sun::ast::BlockExprAST& body) { run(body); });
}

}  // namespace sun::semantic_analysis::passes
