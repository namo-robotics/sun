#include "semantic_analysis/passes/declaration_identity_pass.h"

#include <cstddef>
#include <string>
#include <vector>

#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/exception_ast.h"
#include "ast/expr_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/moon_scope_ast.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/declarations/records/class_declaration_record.h"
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
DeclarationId registerParameter(DeclarationRegistry& table,
                                DeclarationKind kind, const std::string& name,
                                DeclarationId owner, DeclarationId module,
                                DeclarationId origin,
                                const std::vector<std::string>* imported,
                                size_t index) {
  return imported
             ? table.resolveImportedSyntaxDeclaration(imported->at(index), kind,
                                                      name)
             : table.registerDeclaration(kind, name, owner, module, {}, origin);
}

/** Allocate identities for the parameters attached to one declaration. */
template <typename Declaration>
void registerTypeParameters(const Declaration& node,
                            GenericDeclarationRecord& record,
                            DeclarationRegistry& table, DeclarationId module,
                            const DeclarationRecord* origin) {
  const auto& imported = node.sourceDeclaration().imported;
  if (imported &&
      imported->typeParameters.size() != node.getTypeParameters().size()) {
    logAndThrowError(
        "Imported type parameter identities do not match the declaration");
  }
  if (record.typeParameters.empty()) {
    for (size_t i = 0; i < node.getTypeParameters().size(); ++i) {
      record.typeParameters.push_back(registerParameter(
          table, DeclarationKind::TypeParameter,
          node.getTypeParameters()[i].name, table.getDeclarationId(node),
          module, origin ? origin->getTypeParameters().at(i) : DeclarationId{},
          imported ? &imported->typeParameters : nullptr, i));
    }
  }
}

/** Allocate identities for lifetime parameters without resolving lifetimes. */
template <typename Declaration>
void registerLifetimeParameters(const Declaration& node,
                                GenericDeclarationRecord& record,
                                DeclarationRegistry& table,
                                DeclarationId module,
                                const DeclarationRecord* origin) {
  const auto& imported = node.sourceDeclaration().imported;
  if (imported && imported->lifetimeParameters.size() !=
                      node.getLifetimeParameters().size()) {
    logAndThrowError(
        "Imported lifetime identities do not match the declaration");
  }
  if (record.lifetimeParameters.empty()) {
    for (size_t i = 0; i < node.getLifetimeParameters().size(); ++i) {
      record.lifetimeParameters.push_back(registerParameter(
          table, DeclarationKind::LifetimeParameter,
          node.getLifetimeParameters()[i].name, table.getDeclarationId(node),
          module,
          origin ? origin->getLifetimeParameters().at(i) : DeclarationId{},
          imported ? &imported->lifetimeParameters : nullptr, i));
    }
  }
}

/** Register struct-backed declarations while preserving their existing IDs. */
void registerBinding(const ast::SourceDeclaration& source, DeclarationKind kind,
                     const std::string& name, DeclarationRegistry& table,
                     DeclarationId owner, DeclarationId module,
                     DeclarationId origin = {}) {
  if (!table.getDeclarationId(source)) {
    const auto id =
        source.imported
            ? table.resolveImportedSyntaxDeclaration(
                  source.imported->persistentId, kind, name)
            : table.registerDeclaration(kind, name, owner, module, {}, origin);
    table.setDeclarationId(source, id);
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
  const auto sourceId =
      origin ? table_.getDeclarationId(*origin) : DeclarationId{};
  const auto* sourceRecord =
      sourceId ? &table_.getDeclarationRecord(sourceId) : nullptr;
  auto declare = [&](DeclarationKind kind, const std::string& name) {
    auto id = table_.getDeclarationId(root);
    if (!id) {
      const auto& imported = root.sourceDeclaration().imported;
      id = imported ? table_.resolveImportedSyntaxDeclaration(
                          imported->persistentId, kind, name)
           : kind == DeclarationKind::Module
               ? table_.getOrCreateModule(name, module)
               : table_.registerDeclaration(
                     kind, name, owner, module, {},
                     origin ? table_.getDeclarationId(*(origin))
                            : DeclarationId{});
      table_.setDeclarationId(root, id);
    } else {
      module = table_.getDeclarationRecord(id).module;
    }
    /** Reopened modules have no unique node; generated syntax may already have
     * a reserved record before this traversal reaches it. */
    if (kind != DeclarationKind::Module && !state_.getDeclarationSyntax(id)) {
      state_.bindDeclarationSyntax(id, &root);
    }
    return id;
  };
  switch (root.getType()) {
    case ASTNodeType::MOON_SCOPE: {
      const auto& moon = static_cast<const sun::ast::MoonScopeAST&>(root);
      if (!moon.getContentHash().empty()) {
        owner = table_.getOrCreateModule(moon.getContentHash(), module);
        table_.setDeclarationId(root, owner);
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
      auto& record = static_cast<CallableDeclarationRecord&>(
          table_.getMutableDeclarationRecord(owner));
      const auto& imported = proto.sourceDeclaration().imported;
      const auto sourceParameters = table_.getSourceParameters(sourceId);
      registerTypeParameters(proto, record, table_, module, sourceRecord);
      registerLifetimeParameters(proto, record, table_, module, sourceRecord);
      const size_t parameterCount =
          proto.getArgs().size() + proto.hasVariadicParam();
      if (imported && imported->parameters.size() != parameterCount) {
        logAndThrowError(
            "Imported parameter identities do not match the signature");
      }
      if (record.parameters.empty() && !record.variadicParameter) {
        record.fixedParameterCount = proto.getArgs().size();
        for (size_t i = 0; i < parameterCount; ++i) {
          const auto& name = i < proto.getArgs().size()
                                 ? proto.getArgs()[i].first
                                 : proto.getVariadicParamName();
          const auto id = registerParameter(
              table_, DeclarationKind::Parameter, name, owner, module,
              sourceRecord ? sourceParameters.at(i) : DeclarationId{},
              imported ? &imported->parameters : nullptr, i);
          if (i < record.fixedParameterCount) {
            record.parameters.push_back(id);
          } else {
            record.variadicParameter = id;
          }
        }
      }
      if (proto.hasVariadicParam() &&
          record.parameters.size() == record.fixedParameterCount) {
        const auto packSize =
            state_
                .getCallableVariadicTypes(
                    state_.declarationRegistry.getDeclarationId(proto))
                .size();
        for (size_t i = 0; i < packSize; ++i) {
          record.parameters.push_back(table_.registerDeclaration(
              DeclarationKind::Parameter,
              proto.getVariadicParam().getElementLabel(i), owner, module, {},
              sourceRecord ? sourceParameters.at(proto.getArgs().size())
                           : DeclarationId{},
              "variadic-element", i));
        }
      }
      break;
    }
    case ASTNodeType::CLASS_DEFINITION: {
      const auto& node = static_cast<const ClassDefinitionAST&>(root);
      owner = declare(DeclarationKind::Class, node.getName());
      table_.getMutableDeclarationRecord<ClassDeclarationRecord>(owner)
          .hasGenericMethods = node.hasGenericMethods();
      registerTypeParameters(
          node,
          table_.getMutableDeclarationRecord<GenericDeclarationRecord>(
              table_.getDeclarationId(node)),
          table_, module, sourceRecord);
      registerLifetimeParameters(
          node,
          table_.getMutableDeclarationRecord<GenericDeclarationRecord>(
              table_.getDeclarationId(node)),
          table_, module, sourceRecord);
      for (size_t i = 0; i < node.getFields().size(); ++i) {
        const auto& field = node.getFields()[i];
        auto source = origin
                          ? table_.getDeclarationId(
                                static_cast<const ClassDefinitionAST&>(*origin)
                                    .getFields()[i]
                                    .declaration)
                          : DeclarationId{};
        registerBinding(field.declaration, DeclarationKind::Field, field.name,
                        table_, owner, module, source);
      }
      break;
    }
    case ASTNodeType::INTERFACE_DEFINITION: {
      const auto& node = static_cast<const InterfaceDefinitionAST&>(root);
      owner = declare(DeclarationKind::Interface, node.getName());
      registerTypeParameters(
          node,
          table_.getMutableDeclarationRecord<GenericDeclarationRecord>(
              table_.getDeclarationId(node)),
          table_, module, sourceRecord);
      registerLifetimeParameters(
          node,
          table_.getMutableDeclarationRecord<GenericDeclarationRecord>(
              table_.getDeclarationId(node)),
          table_, module, sourceRecord);
      for (size_t i = 0; i < node.getFields().size(); ++i) {
        const auto& field = node.getFields()[i];
        auto source =
            origin ? table_.getDeclarationId(
                         static_cast<const InterfaceDefinitionAST&>(*origin)
                             .getFields()[i]
                             .declaration)
                   : DeclarationId{};
        registerBinding(field.declaration, DeclarationKind::Field, field.name,
                        table_, owner, module, source);
      }
      break;
    }
    case ASTNodeType::ENUM_DEFINITION: {
      const auto& node = static_cast<const EnumDefinitionAST&>(root);
      owner = declare(DeclarationKind::Enum, node.getName());
      registerTypeParameters(
          node,
          table_.getMutableDeclarationRecord<GenericDeclarationRecord>(
              table_.getDeclarationId(node)),
          table_, module, sourceRecord);
      for (size_t i = 0; i < node.getVariants().size(); ++i) {
        const auto& variant = node.getVariants()[i];
        auto source = origin
                          ? table_.getDeclarationId(
                                static_cast<const EnumDefinitionAST&>(*origin)
                                    .getVariants()[i]
                                    .declaration)
                          : DeclarationId{};
        registerBinding(variant.declaration, DeclarationKind::Variant,
                        variant.name, table_, owner, module, source);
      }
      break;
    }
    case ASTNodeType::TRY_CATCH: {
      const auto& statement = static_cast<const ast::TryCatchAST&>(root);
      const auto* source =
          origin ? static_cast<const ast::TryCatchAST*>(origin) : nullptr;
      for (size_t i = 0; i < statement.handlers.size(); ++i) {
        const auto& handler = statement.handlers[i];
        if (!handler.binding) {
          continue;
        }
        const auto& binding =
            static_cast<const ast::VariableCreationAST&>(*handler.binding);
        registerBinding(
            binding.sourceDeclaration(), DeclarationKind::Binding,
            binding.getName(), table_, owner, module,
            source ? table_.getDeclarationId(*source->handlers.at(i).binding)
                   : DeclarationId{});
      }
      break;
    }
    case ASTNodeType::VARIABLE_CREATION:
      // Catch parameters reuse the Binding IDs registered by their try
      // statement.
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
      // Unnamed instantiation requests also need an record for deferred work.
      // They do not publish an alias or introduce a source-visible name.
      declare(DeclarationKind::Alias,
              node.hasAlias() ? node.getAliasName() : "");
      break;
    }
    case ASTNodeType::MATCH: {
      const auto& arms = static_cast<const MatchExprAST&>(root).getArms();
      for (size_t i = 0; i < arms.size(); ++i) {
        for (size_t j = 0; j < arms[i].bindings.size(); ++j) {
          const auto& value = arms[i].bindings[j];
          auto source = origin ? table_.getDeclarationId(
                                     static_cast<const MatchExprAST&>(*origin)
                                         .getArms()[i]
                                         .bindings[j]
                                         .declaration)
                               : DeclarationId{};
          if (!value.isWildcard) {
            registerBinding(value.declaration, DeclarationKind::Binding,
                            value.name, table_, owner, module, source);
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
