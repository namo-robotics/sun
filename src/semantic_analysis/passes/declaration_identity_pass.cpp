#include "semantic_analysis/passes/declaration_identity_pass.h"

#include <cstddef>
#include <string>
#include <vector>

#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/module_path.h"
#include "support/error.h"

using sun::ast::ASTNodeType;
using sun::ast::ClassDefinitionAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::forEachChild;
using sun::ast::InterfaceDefinitionAST;
using sun::ast::MatchExprAST;
using sun::support::logAndThrowError;

/** Provides the ordered preparation and registration passes for analysis. */
namespace sun::semantic_analysis::passes {
/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/** Register one imported binder or allocate a new source binder. */
DeclarationId parameter(DeclarationRegistry& table, DeclarationKind kind,
                        const std::string& name, DeclarationId owner,
                        DeclarationId module, DeclarationId origin,
                        const std::vector<std::string>* imported,
                        size_t index) {
  return imported
             ? table.resolveImportedSyntaxDeclaration(imported->at(index), kind,
                                                      name)
             : table.registerDeclaration(kind, name, owner, module, {}, origin);
}

/** Allocate identities for the parameters attached to one declaration. */
template <typename Declaration>
void parameters(const Declaration& node, DeclarationIdentity& identity,
                DeclarationRegistry& table, DeclarationId module,
                const DeclarationIdentity* origin) {
  if (identity.imported && identity.imported->typeParameters.size() !=
                               node.getTypeParameters().size()) {
    logAndThrowError(
        "Imported type parameter identities do not match the declaration");
  }
  if (identity.typeParameters.empty()) {
    for (size_t i = 0; i < node.getTypeParameters().size(); ++i) {
      identity.typeParameters.push_back(parameter(
          table, DeclarationKind::TypeParameter,
          node.getTypeParameters()[i].name, identity.id, module,
          origin ? origin->typeParameters.at(i) : DeclarationId{},
          identity.imported ? &identity.imported->typeParameters : nullptr, i));
    }
  }
}

/** Allocate identities for lifetime parameters without resolving lifetimes. */
template <typename Declaration>
void lifetimes(const Declaration& node, DeclarationIdentity& identity,
               DeclarationRegistry& table, DeclarationId module,
               const DeclarationIdentity* origin) {
  if (identity.imported && identity.imported->lifetimeParameters.size() !=
                               node.getLifetimeParameters().size()) {
    logAndThrowError(
        "Imported lifetime identities do not match the declaration");
  }
  if (identity.lifetimeParameters.empty()) {
    for (size_t i = 0; i < node.getLifetimeParameters().size(); ++i) {
      identity.lifetimeParameters.push_back(parameter(
          table, DeclarationKind::LifetimeParameter,
          node.getLifetimeParameters()[i].name, identity.id, module,
          origin ? origin->lifetimeParameters.at(i) : DeclarationId{},
          identity.imported ? &identity.imported->lifetimeParameters : nullptr,
          i));
    }
  }
}

/** Register struct-backed declarations while preserving their existing IDs. */
void binding(DeclarationIdentity& identity, DeclarationKind kind,
             const std::string& name, DeclarationRegistry& table,
             DeclarationId owner, DeclarationId module,
             DeclarationId origin = {}) {
  if (!identity.id) {
    identity.id =
        identity.imported
            ? table.resolveImportedSyntaxDeclaration(
                  identity.imported->persistentId, kind, name)
            : table.registerDeclaration(kind, name, owner, module, {}, origin);
    identity.session = table.getSessionIdentity();
  } else {
    if (identity.session.lock() != table.getSessionIdentity()) {
      logAndThrowError(
          "Declaration binding belongs to another analysis session");
    }
    table.getDeclarationRecord(identity.id);
  }
}

}  // namespace

void DeclarationIdentityPass::run(const ExprAST& root, DeclarationId owner,
                                  DeclarationId module,
                                  const ExprAST* origin) const {
  visit(root, owner, module, origin, false);
}

void DeclarationIdentityPass::run(const ExprAST& root,
                                  bool skipImportedMoons) const {
  visit(root, {}, {}, nullptr, skipImportedMoons);
}

void DeclarationIdentityPass::visit(const ExprAST& root, DeclarationId owner,
                                    DeclarationId module, const ExprAST* origin,
                                    bool skipImportedMoons) const {
  if (skipImportedMoons && sun::ast::isImportedMoon(root)) {
    return;
  }
  if (origin && origin->getType() != root.getType()) {
    logAndThrowError("Generated declaration does not match its source syntax");
  }
  const auto* sourceIdentity = origin && table_.getDeclarationId(*(origin))
                                   ? &table_.getDeclarationIdentity(*(origin))
                                   : nullptr;
  if (sourceIdentity && sourceIdentity->id &&
      sourceIdentity->session.lock() != table_.getSessionIdentity()) {
    logAndThrowError(
        "Generated declaration origin belongs to another analysis session");
  }
  auto declare = [&](DeclarationKind kind, const std::string& name) {
    auto id = table_.getDeclarationId(root);
    if (!id) {
      auto& identity = table_.getDeclarationIdentity(root);
      id = identity.imported ? table_.resolveImportedSyntaxDeclaration(
                                   identity.imported->persistentId, kind, name)
           : kind == DeclarationKind::Module
               ? table_.getOrCreateModule(name, module)
               : table_.registerDeclaration(
                     kind, name, owner, module, {},
                     origin ? table_.getDeclarationId(*(origin))
                            : DeclarationId{});
      table_.setDeclarationId(root, id);
      table_.getDeclarationIdentity(root).session = table_.getSessionIdentity();
      // A module may be opened in several places, so no one node declares it.
      if (kind != DeclarationKind::Module) {
        table_.bindAstNode(id, &root);
      }
    } else {
      if (table_.getDeclarationIdentity(root).session.lock() !=
          table_.getSessionIdentity()) {
        logAndThrowError(
            "Declaration binding belongs to another analysis session");
      }
      module = table_.getDeclarationRecord(id).module;
    }
    return id;
  };
  switch (root.getType()) {
    case ASTNodeType::MOON_SCOPE: {
      const auto& moon = static_cast<const sun::ast::MoonScopeAST&>(root);
      if (!moon.getContentHash().empty()) {
        owner = table_.getOrCreateModule(moon.getContentHash(), module);
        table_.setDeclarationId(root, owner);
        table_.getDeclarationIdentity(root).session =
            table_.getSessionIdentity();
        auto hash = moon.getContentHash();
        if (isLibraryHashSegment(hash)) {
          hash = libraryHashOf(hash);
        }
        if (hash.size() == 64 && !table_.getPersistentId(owner)) {
          table_.bindSourceIdentity(owner, hash, 1);
        }
        module = owner;
      }
      break;
    }
    case ASTNodeType::MODULE:
      owner = declare(DeclarationKind::Module,
                      static_cast<const sun::ast::ModuleAST&>(root).getName());
      module = owner;
      break;
    case ASTNodeType::FUNCTION:
    case ASTNodeType::LAMBDA: {
      const auto& proto =
          root.getType() == ASTNodeType::FUNCTION
              ? static_cast<const sun::ast::FunctionAST&>(root).getProto()
              : static_cast<const sun::ast::LambdaAST&>(root).getProto();
      owner = declare(root.getType() == ASTNodeType::FUNCTION
                          ? DeclarationKind::Function
                          : DeclarationKind::Lambda,
                      proto.getName());
      auto& identity = table_.getDeclarationIdentity(proto);
      parameters(proto, identity, table_, module, sourceIdentity);
      if (proto.hasVariadicParam() && identity.variadicParameters.empty()) {
        for (size_t i = 0;
             i < prototypes_.get(proto).getResolvedVariadicTypes().size();
             ++i) {
          identity.variadicParameters.push_back(table_.registerDeclaration(
              DeclarationKind::Parameter,
              proto.getVariadicParam().elementName(i), owner, module, {},
              sourceIdentity
                  ? sourceIdentity->parameters.at(proto.getArgs().size())
                  : DeclarationId{},
              "variadic-element", i));
        }
      }
      lifetimes(proto, identity, table_, module, sourceIdentity);
      const size_t parameterCount =
          proto.getArgs().size() + proto.hasVariadicParam();
      if (identity.imported &&
          identity.imported->parameters.size() != parameterCount) {
        logAndThrowError(
            "Imported parameter identities do not match the signature");
      }
      if (identity.parameters.empty()) {
        for (size_t i = 0; i < parameterCount; ++i) {
          const auto& name = i < proto.getArgs().size()
                                 ? proto.getArgs()[i].first
                                 : proto.getVariadicParamName();
          identity.parameters.push_back(parameter(
              table_, DeclarationKind::Parameter, name, owner, module,
              sourceIdentity ? sourceIdentity->parameters.at(i)
                             : DeclarationId{},
              identity.imported ? &identity.imported->parameters : nullptr, i));
        }
      }
      break;
    }
    case ASTNodeType::CLASS_DEFINITION: {
      const auto& node = static_cast<const ClassDefinitionAST&>(root);
      owner = declare(DeclarationKind::Class, node.getName());
      parameters(node, table_.getDeclarationIdentity(node), table_, module,
                 sourceIdentity);
      lifetimes(node, table_.getDeclarationIdentity(node), table_, module,
                sourceIdentity);
      for (size_t i = 0; i < node.getFields().size(); ++i) {
        const auto& field = node.getFields()[i];
        auto source =
            origin ? table_
                         .getDeclarationIdentity(
                             static_cast<const ClassDefinitionAST&>(*origin)
                                 .getFields()[i]
                                 .declaration)
                         .id
                   : DeclarationId{};
        binding(table_.getDeclarationIdentity(field.declaration),
                DeclarationKind::Field, field.name, table_, owner, module,
                source);
      }
      break;
    }
    case ASTNodeType::INTERFACE_DEFINITION: {
      const auto& node = static_cast<const InterfaceDefinitionAST&>(root);
      owner = declare(DeclarationKind::Interface, node.getName());
      parameters(node, table_.getDeclarationIdentity(node), table_, module,
                 sourceIdentity);
      lifetimes(node, table_.getDeclarationIdentity(node), table_, module,
                sourceIdentity);
      for (size_t i = 0; i < node.getFields().size(); ++i) {
        const auto& field = node.getFields()[i];
        auto source =
            origin ? table_
                         .getDeclarationIdentity(
                             static_cast<const InterfaceDefinitionAST&>(*origin)
                                 .getFields()[i]
                                 .declaration)
                         .id
                   : DeclarationId{};
        binding(table_.getDeclarationIdentity(field.declaration),
                DeclarationKind::Field, field.name, table_, owner, module,
                source);
      }
      break;
    }
    case ASTNodeType::ENUM_DEFINITION: {
      const auto& node = static_cast<const EnumDefinitionAST&>(root);
      owner = declare(DeclarationKind::Enum, node.getName());
      parameters(node, table_.getDeclarationIdentity(node), table_, module,
                 sourceIdentity);
      for (size_t i = 0; i < node.getVariants().size(); ++i) {
        const auto& variant = node.getVariants()[i];
        auto source =
            origin ? table_
                         .getDeclarationIdentity(
                             static_cast<const EnumDefinitionAST&>(*origin)
                                 .getVariants()[i]
                                 .declaration)
                         .id
                   : DeclarationId{};
        binding(table_.getDeclarationIdentity(variant.declaration),
                DeclarationKind::Variant, variant.name, table_, owner, module,
                source);
      }
      break;
    }
    case ASTNodeType::VARIABLE_CREATION:
      declare(
          DeclarationKind::Variable,
          static_cast<const sun::ast::VariableCreationAST&>(root).getName());
      break;
    case ASTNodeType::REFERENCE_CREATION:
      declare(
          DeclarationKind::Reference,
          static_cast<const sun::ast::ReferenceCreationAST&>(root).getName());
      break;
    case ASTNodeType::FOR_IN_LOOP:
      declare(DeclarationKind::Binding,
              static_cast<const sun::ast::ForInExprAST&>(root).getLoopVar());
      break;
    case ASTNodeType::DECLARE_TYPE: {
      const auto& node = static_cast<const sun::ast::DeclareTypeAST&>(root);
      // Unnamed instantiation requests also need an identity for deferred work.
      // They do not publish an alias or introduce a source-visible name.
      declare(DeclarationKind::Alias, node.hasAlias() ? node.getAliasName() : "");
      break;
    }
    case ASTNodeType::MATCH: {
      const auto& arms = static_cast<const MatchExprAST&>(root).getArms();
      for (size_t i = 0; i < arms.size(); ++i) {
        for (size_t j = 0; j < arms[i].bindings.size(); ++j) {
          const auto& value = arms[i].bindings[j];
          auto source = origin
                            ? table_
                                  .getDeclarationIdentity(
                                      static_cast<const MatchExprAST&>(*origin)
                                          .getArms()[i]
                                          .bindings[j]
                                          .declaration)
                                  .id
                            : DeclarationId{};
          if (!value.isWildcard) {
            binding(table_.getDeclarationIdentity(value.declaration),
                    DeclarationKind::Binding, value.name, table_, owner, module,
                    source);
          }
        }
      }
      break;
    }

    default:
      break;
  }
  std::vector<const ExprAST*> sourceChildren;
  if (origin) {
    forEachChild(*origin, [&](const ExprAST& child) {
      sourceChildren.push_back(&child);
    });
  }
  size_t index = 0;
  forEachChild(root, [&](const ExprAST& child) {
    visit(child, owner, module, origin ? sourceChildren.at(index++) : nullptr,
          skipImportedMoons);
  });
}

/** Assign identities to every imported bundle before later registration passes.
 */
void DeclarationIdentityPass::run(
    const std::vector<sun::ast::MoonScopeAST*>& imports) const {
  for (auto* moon : imports) {
    run(*moon);
  }
}

}  // namespace sun::semantic_analysis::passes
