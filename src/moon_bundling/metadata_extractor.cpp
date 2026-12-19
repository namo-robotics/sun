// metadata_extractor.cpp — Extract module metadata as protobuf from the
// analyzed program

#include "moon_bundling/metadata_extractor.h"

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "ast.pb.h"
#include "ast/ast_common.h"
#include "ast/call_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/module_ast.h"
#include "ast/moon_scope_ast.h"
#include "ast/prototype_ast.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "moon.pb.h"
#include "moon_bundling/metadata_types.h"
#include "moon_bundling/semantic_metadata_types.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/declarations/field_declaration_record.h"
#include "semantic_analysis/program/declarations/function_declaration_record.h"
#include "semantic_analysis/program/declarations/parameter_declaration_record.h"
#include "semantic_analysis/program/declarations/variable_declaration_record.h"
#include "semantic_analysis/program/declarations/variant_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/visibility.h"
#include "serialization/ast_serializer.h"
#include "support/error.h"
#include "support/source_file.h"

using sun::semantic_analysis::DeclarationId;
using sun::semantic_analysis::PersistentDeclarationId;
using sun::semantic_analysis::Visibility;

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ClassDefinitionAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::FunctionAST;
using sun::ast::InterfaceDefinitionAST;
using sun::ast::VariableCreationAST;

/** Builds and loads compiled Moon libraries and their declaration metadata. */
namespace sun::moon_bundling {
namespace pbc = sun::proto::ast;

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

using sun::serialization::ASTSerializer;
namespace semantic = sun::semantic_analysis::program;

/** Matches retained declaration syntax to its independently published metadata.
 */
class ExportRecords {
 public:
  const semantic::SemanticUnit& program;
  const sun::semantic_analysis::DeclarationRegistry& syntaxDeclarations;

  /** Retain the frontend records used by syntax export; identities are shared.
   */
  ExportRecords(const semantic::SemanticUnit& program,
                const sun::semantic_analysis::DeclarationRegistry& declarations)
      : program(program), syntaxDeclarations(declarations) {}

  /** Validate that a source declaration was retained in the published program.
   */
  semantic::DeclarationId id(DeclarationId source) const {
    program.declarations().get(source);
    return source;
  }

  /** Replace a concrete prototype's types with selected semantic type uses. */
  void signature(const FunctionAST& source, pbc::Prototype& output) const {
    const auto& function =
        program.declarations().get<semantic::FunctionDeclarationRecord>(
            id(syntaxDeclarations.getDeclarationId(source)));
    if (function.definition == semantic::DefinitionKind::Template) {
      return;
    }
    const auto& type = program.types().get(function.type);
    const size_t receiver = function.parameters.size() - output.args_size();
    if (receiver > 1) {
      sun::support::logAndThrowError(
          "Exported signature has incompatible parameter syntax");
    }
    for (int i = 0; i < output.args_size(); ++i) {
      const auto& parameter =
          program.declarations().get<semantic::ParameterDeclarationRecord>(
              function.parameters[i + receiver]);
      *output.mutable_args(i)->mutable_type() =
          exportSemanticType(program, parameter.type, parameter.lifetimes);
    }
    *output.mutable_return_type() =
        exportSemanticType(program, type.result,
                           function.lifetimes.results.empty()
                               ? semantic::LifetimeContract{}
                               : function.lifetimes.results.front());
    output.mutable_return_type()->set_can_error(type.canThrow);
  }
};

/**
 * Check if a function/method is generic (has type parameters)
 */
bool isGeneric(const sun::ast::PrototypeAST& proto) {
  return proto.isGeneric() || proto.hasVariadicParam();
}

/**
 * Clear the body of a FunctionDef proto (keep only signature)
 */
void clearBody(pbc::FunctionDef* func) {
  func->mutable_body()->clear_body();
  func->set_field_initializer_count(0);
}

/**
 * Clear the bodies of the non-generic methods of a ClassDef or InterfaceDef.
 * A generic owner keeps every body, since importers instantiate them.
 */
template <typename Proto, typename Definition>
void clearNonGenericBodies(Proto* proto, const Definition& original) {
  if (!original.getTypeParameters().empty()) {
    return;
  }
  const auto& methods = original.getMethods();
  for (int i = 0; i < proto->methods_size() && i < (int)methods.size(); ++i) {
    if (!isGeneric(methods[i].function->getProto())) {
      clearBody(proto->mutable_methods(i)->mutable_function());
    }
  }
}

/**
 * Extract a function and add to metadata
 */
void extractFunction(const FunctionAST& func, moon::ModuleMetadata& metadata,
                     const ASTSerializer& serializer,
                     const ExportRecords& records) {
  if (func.isExtern() && !func.isCExtern()) {
    return;
  }
  // Serialize the function AST to proto
  pbc::ASTNode node = serializer.serialize(func);

  // Add to metadata
  pbc::FunctionDef* funcDef = metadata.add_functions();
  *funcDef = std::move(*node.mutable_function_def());
  if (node.has_location()) {
    *funcDef->mutable_location() = node.location();
  }

  // Clear body if not generic
  if (!isGeneric(func.getProto())) {
    records.signature(func, *funcDef->mutable_proto());
    clearBody(funcDef);
  }
}

/**
 * Extract a class and add to metadata
 */
void extractClass(const ClassDefinitionAST& cls, moon::ModuleMetadata& metadata,
                  const ASTSerializer& serializer,
                  const ExportRecords& records) {
  // Serialize the class AST to proto
  pbc::ASTNode node = serializer.serialize(cls);

  // Add to metadata
  pbc::ClassDef* classDef = metadata.add_classes();
  *classDef = std::move(*node.mutable_class_def());
  if (node.has_location()) {
    *classDef->mutable_location() = node.location();
  }

  const auto sourceId =
      records.id(records.syntaxDeclarations.getDeclarationId(cls));
  // The writer verifies these selected instances against the emitted code.
  for (auto instanceId : records.program.declarations().ids()) {
    const auto& instance = records.program.declarations().get(instanceId);
    if (instance.getKind() != semantic::DeclarationKind::Class ||
        !instance.specialization ||
        instance.specialization->origin != sourceId) {
      continue;
    }
    auto* candidate = classDef->add_compiled_specializations();
    candidate->set_declaration_persistent_id(
        records.program.persistentId(instanceId).encoding());
    for (auto methodId : records.program.declarations().ids()) {
      const auto& method = records.program.declarations().get(methodId);
      if (method.owner == instanceId &&
          method.getKind() == semantic::DeclarationKind::Function &&
          method.definition != semantic::DefinitionKind::Template) {
        candidate->add_method_symbols(method.externalSymbol);
      }
    }
  }
  if (!cls.isGeneric()) {
    for (size_t i = 0; i < cls.getFields().size(); ++i) {
      const auto& field =
          records.program.declarations().get<semantic::FieldDeclarationRecord>(
              records.id(
                  records.syntaxDeclarations
                      .getDeclarationIdentity(cls.getFields()[i].declaration)
                      .id));
      *classDef->mutable_fields(i)->mutable_type() =
          exportSemanticType(records.program, field.type, field.lifetimes);
    }
    for (size_t i = 0; i < cls.getMethods().size(); ++i) {
      const auto& method = *cls.getMethods()[i].function;
      if (!(method.getProto().isGeneric() ||
            method.getProto().hasVariadicParam())) {
        records.signature(
            method,
            *classDef->mutable_methods(i)->mutable_function()->mutable_proto());
      }
    }
  }
  clearNonGenericBodies(classDef, cls);
  // Consumers regenerate inherited generic defaults in their own class context.
  if (!cls.isGeneric()) {
    for (size_t i = cls.getMethods().size(); i > 0; --i) {
      const auto& method =
          records.program.declarations()
              .get<semantic::FunctionDeclarationRecord>(
                  records.id(records.syntaxDeclarations.getDeclarationId(
                      *(cls.getMethods()[i - 1].function))));
      if (method.definition == semantic::DefinitionKind::Template &&
          method.isInheritedDefault) {
        classDef->mutable_methods()->DeleteSubrange(static_cast<int>(i - 1), 1);
      }
    }
  }
}

/**
 * Extract an interface and add to metadata
 */
void extractInterface(const InterfaceDefinitionAST& iface,
                      moon::ModuleMetadata& metadata,
                      const ASTSerializer& serializer,
                      const ExportRecords& records) {
  // Serialize the interface AST to proto
  pbc::ASTNode node = serializer.serialize(iface);

  // Add to metadata
  pbc::InterfaceDef* ifaceDef = metadata.add_interfaces();
  *ifaceDef = std::move(*node.mutable_interface_def());
  if (node.has_location()) {
    *ifaceDef->mutable_location() = node.location();
  }

  if (!iface.isGeneric()) {
    for (size_t i = 0; i < iface.getFields().size(); ++i) {
      const auto& field =
          records.program.declarations().get<semantic::FieldDeclarationRecord>(
              records.id(
                  records.syntaxDeclarations
                      .getDeclarationIdentity(iface.getFields()[i].declaration)
                      .id));
      *ifaceDef->mutable_fields(i)->mutable_type() =
          exportSemanticType(records.program, field.type, field.lifetimes);
    }
    for (size_t i = 0; i < iface.getMethods().size(); ++i) {
      const auto& method = *iface.getMethods()[i].function;
      if (!isGeneric(method.getProto())) {
        records.signature(
            method,
            *ifaceDef->mutable_methods(i)->mutable_function()->mutable_proto());
      }
    }
  }
  // Consumers specialize default bodies for their concrete class layouts.
}

/**
 * Extract a module-level variable and add to metadata.
 * The initializer is dropped: this bundle's bitcode already holds the
 * initialized storage, and importers reference that symbol rather than
 * defining their own copy. What an importer does get is the type, written out
 * when the source left it to inference, and the value of a `const` that was
 * computed at compile time, so the importer can compute with it too.
 */
void extractGlobal(const VariableCreationAST& var,
                   moon::ModuleMetadata& metadata,
                   const ASTSerializer& serializer,
                   const ExportRecords& records) {
  pbc::ASTNode node = serializer.serialize(var);
  pbc::VariableCreation* global = metadata.add_globals();
  *global = std::move(*node.mutable_variable_creation());
  const auto id = records.id(records.syntaxDeclarations.getDeclarationId(var));
  const auto& declaration =
      records.program.declarations().get<semantic::VariableDeclarationRecord>(
          id);
  *global->mutable_type_annotation() = exportSemanticType(
      records.program, declaration.type, declaration.lifetimes);
  global->clear_value();
  if (declaration.isConst) {
    for (const auto& initializer : records.program.initializationOrder()) {
      if (initializer.declaration == id && initializer.constantEvalResult) {
        exportSemanticConstant(records.program, *initializer.constantEvalResult,
                               *global->mutable_constant_value());
        break;
      }
    }
  }
}

/**
 * Extract an enum and add to metadata
 */
void extractEnum(const EnumDefinitionAST& enumDef,
                 moon::ModuleMetadata& metadata,
                 const ASTSerializer& serializer,
                 const ExportRecords& records) {
  // Serialize the enum AST to proto
  pbc::ASTNode node = serializer.serialize(enumDef);

  // Add to metadata
  pbc::EnumDef* enumProto = metadata.add_enums();
  *enumProto = std::move(*node.mutable_enum_def());
  if (node.has_location()) {
    *enumProto->mutable_location() = node.location();
  }
  if (!enumDef.isGeneric()) {
    for (size_t i = 0; i < enumDef.getVariants().size(); ++i) {
      const auto& variant =
          records.program.declarations()
              .get<semantic::VariantDeclarationRecord>(
                  records.id(records.syntaxDeclarations
                                 .getDeclarationIdentity(
                                     enumDef.getVariants()[i].declaration)
                                 .id));
      auto* output = enumProto->mutable_variants(i);
      output->clear_payload_types();
      for (auto type : variant.payloadTypes) {
        *output->add_payload_types() =
            exportSemanticType(records.program, type);
      }
    }
  }
}

}  // namespace

/** Exports library declaration metadata from an analyzed program. */
std::vector<moon::ModuleMetadata> prepareLibraryMetadata(
    const BlockExprAST& program, sun::semantic_analysis::SemanticContext& ctx,
    const semantic::SemanticUnit& semanticUnit, const std::string& bundleHash) {
  auto& declarations = ctx.state().declarationRegistry;
  const ExportRecords records(semanticUnit, declarations);
  ASTSerializer serializer(
      {.declarations = &declarations, .include_location = true});
  std::vector<moon::ModuleMetadata> result;
  std::map<std::pair<std::string, sun::support::SourceFileId>, size_t> entries;
  std::map<std::string, DeclarationId> moduleIdentities;
  auto entry = [&](const std::string& path,
                   const sun::ast::ExprAST& stmt) -> moon::ModuleMetadata& {
    auto [it, added] =
        entries.try_emplace({path, stmt.getSourceFileId()}, result.size());
    if (added) {
      auto& md = result.emplace_back();
      md.set_module_name(path);
      md.set_content_hash(bundleHash);
      md.set_source_hash(bundleHash + "-" + std::to_string(it->second));
      md.set_source_path(stmt.getLocation().filePath.value_or(""));
      auto module = moduleIdentities[path];
      std::vector<std::string> modules;
      while (module) {
        const auto& record = declarations.getDeclarationRecord(module);
        if (record.name.starts_with("$")) {
          break;
        }
        modules.push_back(
            PersistentDeclarationId::fromDeclaration(module, declarations)
                .encoding());
        module = record.owner;
      }
      for (auto it = modules.rbegin(); it != modules.rend(); ++it) {
        md.add_module_declarations(*it);
      }
    }
    return result[it->second];
  };
  std::function<void(const BlockExprAST&, std::string, Visibility)> walk =
      [&](const BlockExprAST& block, std::string path, Visibility visibility) {
        for (const auto& stmt : block.getBody()) {
          sun::semantic_analysis::SemanticContext::SourceFileGuard file(
              ctx, stmt->getSourceFileId());
          sun::semantic_analysis::SemanticContext::LocationGuard location(
              ctx, stmt->getLocation());
          if (auto* moon =
                  dynamic_cast<const sun::ast::MoonScopeAST*>(stmt.get())) {
            if (!moon->isOwnBundle()) {
              continue;
            }
            sun::semantic_analysis::SemanticContext::ScopeSwitchGuard scope(
                ctx, ctx.lookupModuleScope(moon->getContentHash()));
            walk(moon->getBody(), "", Visibility::Private);
            continue;
          }
          if (auto* module =
                  dynamic_cast<const sun::ast::ModuleAST*>(stmt.get())) {
            auto nested = path.empty() ? module->getName()
                                       : path + "." + module->getName();
            moduleIdentities[nested] =
                records.syntaxDeclarations.getDeclarationId(*(module));
            entry(nested, *module)
                .set_visibility(module->isPublic() ? pbc::PUBLIC
                                                   : pbc::PRIVATE);
            sun::semantic_analysis::SemanticContext::ScopeSwitchGuard scope(
                ctx, ctx.scope()->childModules.at(module->getName()).get());
            walk(module->getBody(), nested, module->getVisibility());
            continue;
          }
          moon::ModuleMetadata temporary;
          if (auto* function = dynamic_cast<const FunctionAST*>(stmt.get())) {
            if (function->isTest()) {
              continue;
            }
            extractFunction(*function, temporary, serializer, records);
          } else if (auto* cls =
                         dynamic_cast<const ClassDefinitionAST*>(stmt.get())) {
            extractClass(*cls, temporary, serializer, records);
          } else if (auto* iface = dynamic_cast<const InterfaceDefinitionAST*>(
                         stmt.get())) {
            extractInterface(*iface, temporary, serializer, records);
          } else if (auto* enumeration =
                         dynamic_cast<const EnumDefinitionAST*>(stmt.get())) {
            extractEnum(*enumeration, temporary, serializer, records);
          } else if (auto* variable =
                         dynamic_cast<const VariableCreationAST*>(stmt.get())) {
            extractGlobal(*variable, temporary, serializer, records);
          } else if (auto* check =
                         dynamic_cast<const sun::ast::GenericCallAST*>(
                             stmt.get());
                     check && check->getFunctionName() == "_assert_c_layout") {
            *temporary.add_c_binding_assertions() = serializer.serialize(*stmt);
          } else if (auto* call =
                         dynamic_cast<const sun::ast::CallExprAST*>(stmt.get());
                     call &&
                     dynamic_cast<const sun::ast::VariableReferenceAST*>(
                         call->getCallee()) &&
                     static_cast<const sun::ast::VariableReferenceAST*>(
                         call->getCallee())
                             ->getName() == "_assert_c_target") {
            *temporary.add_c_binding_assertions() = serializer.serialize(*stmt);
          } else if (stmt->getType() == ASTNodeType::USING) {
            *temporary.add_using_declarations() = serializer.serialize(*stmt);
          } else {
            continue;
          }
          bindMetadataTypes(temporary, ctx);
          bindMetadataModules(temporary, ctx);
          auto& md = entry(path, *stmt);
          md.set_visibility(visibility == Visibility::Public ? pbc::PUBLIC
                                                             : pbc::PRIVATE);
          md.MergeFrom(temporary);
        }
      };
  walk(program, "", Visibility::Private);
  if (!result.empty()) {
    std::map<PersistentDeclarationId, DeclarationId> originals;
    for (auto id : declarations.getDeclarationIds()) {
      const auto& record = declarations.getDeclarationRecord(id);
      if (declarations.getPersistentId(id) && record.bundleHash == bundleHash) {
        originals.emplace(*declarations.getPersistentId(id), id);
      }
    }
    auto key = [&](DeclarationId id) {
      return id ? PersistentDeclarationId::fromDeclaration(id, declarations)
                      .encoding()
                : std::string{};
    };
    for (const auto& [persistent, id] : originals) {
      const auto& record = declarations.getDeclarationRecord(id);
      auto* out = result.front().add_declarations();
      out->set_persistent_id(persistent.encoding());
      out->set_kind(static_cast<sun::moon::DeclarationKind>(
          declarations.getSourceKind(id)));
      out->set_name(record.name);
      out->set_owner(key(record.owner));
      out->set_module(key(record.module));
    }
  }
  return result;
}

}  // namespace sun::moon_bundling
