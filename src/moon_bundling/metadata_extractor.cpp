// metadata_extractor.cpp — Extract module metadata as protobuf from the
// analyzed program

#include "moon_bundling/metadata_extractor.h"

#include <cstddef>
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
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/records/field_declaration_record.h"
#include "semantic_analysis/declarations/records/function_declaration_record.h"
#include "semantic_analysis/declarations/records/parameter_declaration_record.h"
#include "semantic_analysis/declarations/records/variable_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "semantic_analysis/visibility.h"
#include "serialization/ast_serializer.h"
#include "support/error.h"
#include "support/source_file.h"

using sun::semantic_analysis::DeclarationId;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DeclarationRegistry;
using sun::semantic_analysis::DefinitionKind;
using sun::semantic_analysis::FieldDeclarationRecord;
using sun::semantic_analysis::FunctionDeclarationRecord;
using sun::semantic_analysis::LifetimeContract;
using sun::semantic_analysis::ParameterDeclarationRecord;
using sun::semantic_analysis::PersistentDeclarationId;
using sun::semantic_analysis::AnalysisContext;
using sun::semantic_analysis::VariableDeclarationRecord;
using sun::semantic_analysis::VariantDeclarationRecord;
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
namespace program = sun::semantic_analysis::program;

/** Matches retained declaration syntax to its independently published metadata.
 */
class ExportRecords {
 public:
  const program::SemanticUnit& program;
  const DeclarationRegistry& syntaxDeclarations;

  /** Retain the frontend records used by syntax export; identities are shared.
   */
  ExportRecords(const program::SemanticUnit& program,
                const DeclarationRegistry& declarations)
      : program(program), syntaxDeclarations(declarations) {}

  /** Validate that a source declaration was retained in the published program.
   */
  template <typename Syntax>
  DeclarationId getPublishedDeclarationId(const Syntax& source) const {
    const auto id = syntaxDeclarations.getDeclarationId(source);
    program.declarations().getDefinedRecord(id);
    return id;
  }

  /** Replace a concrete prototype's types with selected semantic type uses. */
  void exportSignature(const FunctionAST& source,
                       pbc::Prototype& output) const {
    const auto& function =
        program.declarations().getDefinedRecord<FunctionDeclarationRecord>(
            getPublishedDeclarationId(source));
    if (function.definition == DefinitionKind::Template) {
      return;
    }
    const auto& type = program.types().getTypeRecord(function.type);
    if (function.parameters.size() != static_cast<size_t>(output.args_size())) {
      sun::support::logAndThrowError(
          "Exported signature has incompatible parameter syntax");
    }
    for (int i = 0; i < output.args_size(); ++i) {
      const auto& parameter =
          program.declarations().getDefinedRecord<ParameterDeclarationRecord>(
              function.parameters[i]);
      *output.mutable_args(i)->mutable_type() =
          exportSemanticType(program, parameter.type, parameter.lifetimes);
    }
    *output.mutable_return_type() =
        exportSemanticType(program, type.result,
                           function.lifetimes.results.empty()
                               ? LifetimeContract{}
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
    records.exportSignature(func, *funcDef->mutable_proto());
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

  const auto sourceId = records.getPublishedDeclarationId(cls);
  // The writer verifies these selected instances against the emitted code.
  for (auto instanceId : records.program.declarations().ids()) {
    const auto& instance =
        records.program.declarations().getDefinedRecord(instanceId);
    if (instance.getKind() != DeclarationKind::Class ||
        !instance.getSpecialization() ||
        instance.getSpecialization()->origin != sourceId) {
      continue;
    }
    auto* candidate = classDef->add_compiled_specializations();
    candidate->set_declaration_persistent_id(
        records.program.persistentId(instanceId).encoding());
    for (auto methodId : records.program.declarations().ids()) {
      const auto& method =
          records.program.declarations().getDefinedRecord(methodId);
      if (method.owner == instanceId &&
          method.getKind() == DeclarationKind::Function &&
          method.definition != DefinitionKind::Template) {
        candidate->add_method_symbols(method.getExternalSymbol());
      }
    }
  }
  if (!cls.isGeneric()) {
    for (size_t i = 0; i < cls.getFields().size(); ++i) {
      const auto& field = records.program.declarations()
                              .getDefinedRecord<FieldDeclarationRecord>(
                                  records.getPublishedDeclarationId(
                                      cls.getFields()[i].declaration));
      *classDef->mutable_fields(i)->mutable_type() =
          exportSemanticType(records.program, field.type, field.lifetimes);
    }
    for (size_t i = 0; i < cls.getMethods().size(); ++i) {
      const auto& method = *cls.getMethods()[i].function;
      if (!(method.getProto().isGeneric() ||
            method.getProto().hasVariadicParam())) {
        records.exportSignature(
            method,
            *classDef->mutable_methods(i)->mutable_function()->mutable_proto());
      }
    }
  }
  clearNonGenericBodies(classDef, cls);
  // Consumers regenerate inherited generic defaults in their own class context.
  if (!cls.isGeneric()) {
    for (size_t i = cls.getMethods().size(); i > 0; --i) {
      const auto& method = records.program.declarations()
                               .getDefinedRecord<FunctionDeclarationRecord>(
                                   records.getPublishedDeclarationId(
                                       *(cls.getMethods()[i - 1].function)));
      if (method.definition == DefinitionKind::Template &&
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
      const auto& field = records.program.declarations()
                              .getDefinedRecord<FieldDeclarationRecord>(
                                  records.getPublishedDeclarationId(
                                      iface.getFields()[i].declaration));
      *ifaceDef->mutable_fields(i)->mutable_type() =
          exportSemanticType(records.program, field.type, field.lifetimes);
    }
    for (size_t i = 0; i < iface.getMethods().size(); ++i) {
      const auto& method = *iface.getMethods()[i].function;
      if (!isGeneric(method.getProto())) {
        records.exportSignature(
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
  const auto id = records.getPublishedDeclarationId(var);
  const auto& declaration =
      records.program.declarations()
          .getDefinedRecord<VariableDeclarationRecord>(id);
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
      const auto& variant = records.program.declarations()
                                .getDefinedRecord<VariantDeclarationRecord>(
                                    records.getPublishedDeclarationId(
                                        enumDef.getVariants()[i].declaration));
      auto* output = enumProto->mutable_variants(i);
      output->clear_payload_types();
      for (auto type : variant.payloadTypes) {
        *output->add_payload_types() =
            exportSemanticType(records.program, type);
      }
    }
  }
}

/** Collects one bundle's metadata while preserving source order and scopes.
 * For example, reopened module fragments share a path but retain separate
 * entries when they come from different source files. */
class LibraryMetadataBuilder {
 public:
  /** Borrow the analysis data used throughout one export.
   * @param context Definition scopes used to bind serialized names.
   * @param program Published declarations and types.
   * @param bundleHash Identity of the bundle being exported.
   */
  LibraryMetadataBuilder(AnalysisContext& context,
                         const program::SemanticUnit& program,
                         const std::string& bundleHash)
      : context_(context),
        declarations_(context.state().declarationRegistry),
        records_(program, declarations_),
        serializer_({.declarations = &declarations_, .include_location = true}),
        bundleHash_(bundleHash) {}

  /** Collect source metadata, then append declarations in persistent-ID order.
   * @param program Retained source syntax for the analyzed bundle.
   * @return Owned module metadata, including the bundle's declaration table.
   */
  std::vector<moon::ModuleMetadata> build(const BlockExprAST& program) {
    collectBlock(program, "", {}, Visibility::Private);
    appendDeclarationRecords();
    return std::move(modules_);
  }

 private:
  /** Visit declarations in source order using their file and location context.
   * @param block Syntax in the current definition scope.
   * @param path Dotted logical module path, empty for root declarations.
   * @param module Local ID of the module, empty for root declarations.
   * @param visibility Visibility of the containing module.
   */
  void collectBlock(const BlockExprAST& block, const std::string& path,
                    DeclarationId module, Visibility visibility) {
    for (const auto& statement : block.getBody()) {
      AnalysisContext::SourceFileGuard file(context_,
                                            statement->getSourceFileId());
      AnalysisContext::LocationGuard location(context_,
                                              statement->getLocation());
      if (statement->getType() == sun::ast::ASTNodeType::SOURCE_FILE) {
        collectBlock(static_cast<const BlockExprAST&>(*statement), path, module,
                     visibility);
      } else if (const auto* bundle =
                     dynamic_cast<const sun::ast::MoonScopeAST*>(statement.get())) {
        collectOwnBundle(*bundle);
      } else if (const auto* nested = dynamic_cast<const sun::ast::ModuleAST*>(
                     statement.get())) {
        collectModule(*nested, path);
      } else {
        collectDeclaration(*statement, path, module, visibility);
      }
    }
  }

  /** Enter this bundle's source scope; dependency bundles are not re-exported.
   */
  void collectOwnBundle(const sun::ast::MoonScopeAST& bundle) {
    if (!bundle.isOwnBundle()) {
      return;
    }
    AnalysisContext::ScopeSwitchGuard scope(
        context_, context_.lookupModuleScope(bundle.getContentHash()));
    collectBlock(bundle.getBody(), "", {}, Visibility::Private);
  }

  /** Create a module entry even when it is empty, then visit its declarations.
   * @param module Module syntax in its parent's definition scope.
   * @param parentPath Dotted path of the containing module.
   */
  void collectModule(const sun::ast::ModuleAST& module,
                     const std::string& parentPath) {
    const auto path = parentPath.empty() ? module.getName()
                                         : parentPath + "." + module.getName();
    const auto id = declarations_.getDeclarationId(module);
    getModuleMetadata(path, id, module)
        .set_visibility(module.isPublic() ? pbc::PUBLIC : pbc::PRIVATE);
    AnalysisContext::ScopeSwitchGuard scope(
        context_, context_.scope()->childModules.at(module.getName()).get());
    collectBlock(module.getBody(), path, id, module.getVisibility());
  }

  /** Serialize one declaration and resolve its names before merging metadata.
   * @param statement Source declaration in its definition scope.
   * @param path Dotted logical module path.
   * @param module Local ID of the containing module, or empty at root.
   * @param visibility Visibility of the containing module.
   */
  void collectDeclaration(const sun::ast::ExprAST& statement,
                          const std::string& path, DeclarationId module,
                          Visibility visibility) {
    moon::ModuleMetadata declaration;
    if (!serializeDeclaration(statement, declaration)) {
      return;
    }
    bindMetadataTypes(declaration, context_);
    bindMetadataModules(declaration, context_);
    auto& metadata = getModuleMetadata(path, module, statement);
    metadata.set_visibility(visibility == Visibility::Public ? pbc::PUBLIC
                                                             : pbc::PRIVATE);
    metadata.MergeFrom(declaration);
  }

  /** Serialize exportable syntax, excluding tests and merged partial classes.
   * @param statement Declaration or binding assertion to inspect.
   * @param metadata Destination for the declaration's serialized metadata.
   * @return Whether anything was exported.
   */
  bool serializeDeclaration(const sun::ast::ExprAST& statement,
                            moon::ModuleMetadata& metadata) {
    if (const auto* function = dynamic_cast<const FunctionAST*>(&statement)) {
      if (function->isTest()) {
        return false;
      }
      extractFunction(*function, metadata, serializer_, records_);
    } else if (const auto* definition =
                   dynamic_cast<const ClassDefinitionAST*>(&statement)) {
      /** Partial methods are exported with their primary declaration. */
      if (definition->isPartial()) {
        partialClassTargets_.emplace(
            declarations_.getDeclarationId(*definition),
            context_.expressionFacts().target(*definition));
        return false;
      }
      extractClass(*definition, metadata, serializer_, records_);
    } else if (const auto* interface =
                   dynamic_cast<const InterfaceDefinitionAST*>(&statement)) {
      extractInterface(*interface, metadata, serializer_, records_);
    } else if (const auto* enumeration =
                   dynamic_cast<const EnumDefinitionAST*>(&statement)) {
      extractEnum(*enumeration, metadata, serializer_, records_);
    } else if (const auto* variable =
                   dynamic_cast<const VariableCreationAST*>(&statement)) {
      extractGlobal(*variable, metadata, serializer_, records_);
    } else if (isBindingAssertion(statement)) {
      *metadata.add_c_binding_assertions() = serializer_.serialize(statement);
    } else if (statement.getType() == ASTNodeType::USING) {
      *metadata.add_using_declarations() = serializer_.serialize(statement);
    } else {
      return false;
    }
    return true;
  }

  /** Recognize the layout and target assertions retained for library consumers.
   */
  static bool isBindingAssertion(const sun::ast::ExprAST& statement) {
    if (const auto* call =
            dynamic_cast<const sun::ast::GenericCallAST*>(&statement)) {
      return call->getFunctionName() == "_assert_c_layout";
    }
    const auto* call = dynamic_cast<const sun::ast::CallExprAST*>(&statement);
    if (!call) {
      return false;
    }
    const auto* callee =
        dynamic_cast<const sun::ast::VariableReferenceAST*>(call->getCallee());
    return callee && callee->getName() == "_assert_c_target";
  }

  /** Reuse metadata for a module/file pair, initializing new entries in order.
   * @param path Dotted logical module path.
   * @param module Local ID used to record the enclosing module chain.
   * @param source Declaration supplying the file identity and source path.
   * @return Metadata for this module fragment.
   */
  moon::ModuleMetadata& getModuleMetadata(const std::string& path,
                                          DeclarationId module,
                                          const sun::ast::ExprAST& source) {
    const auto [entry, added] = entries_.try_emplace(
        std::make_pair(path, source.getSourceFileId()), modules_.size());
    if (added) {
      auto& metadata = modules_.emplace_back();
      metadata.set_module_name(path);
      metadata.set_content_hash(bundleHash_);
      metadata.set_source_hash(bundleHash_ + "-" +
                               std::to_string(entry->second));
      metadata.set_source_path(source.getLocation().filePath.value_or(""));
      appendModuleChain(metadata, module);
    }
    return modules_[entry->second];
  }

  /** Append enclosing module persistent IDs from outermost to innermost.
   * @param metadata Destination for the module chain.
   * @param module Innermost module local ID; synthetic bundle scopes are
   * omitted.
   */
  void appendModuleChain(moon::ModuleMetadata& metadata, DeclarationId module) {
    std::vector<std::string> chain;
    while (module) {
      const auto& record = declarations_.getDeclarationRecord(module);
      if (record.name.starts_with("$")) {
        break;
      }
      chain.push_back(encodeDeclarationId(module));
      module = record.owner;
    }
    for (auto entry = chain.rbegin(); entry != chain.rend(); ++entry) {
      metadata.add_module_declarations(*entry);
    }
  }

  /** Append this bundle's declarations once, in deterministic persistent order.
   * Partial syntax has no independent published class and is excluded. */
  void appendDeclarationRecords() {
    if (modules_.empty()) {
      return;
    }
    std::map<PersistentDeclarationId, DeclarationId> originals;
    for (auto id : declarations_.getDeclarationIds()) {
      if (partialClassTargets_.contains(id)) {
        continue;
      }
      const auto& record = declarations_.getDeclarationRecord(id);
      const auto persistent = declarations_.getPersistentId(id);
      if (persistent && record.bundleHash == bundleHash_) {
        originals.emplace(*persistent, id);
      }
    }
    for (const auto& [persistent, id] : originals) {
      const auto& record = declarations_.getDeclarationRecord(id);
      auto* output = modules_.front().add_declarations();
      output->set_persistent_id(persistent.encoding());
      output->set_kind(static_cast<sun::moon::DeclarationKind>(
          declarations_.getSourceKind(id)));
      output->set_name(record.name);
      output->set_owner(encodeDeclarationId(getPrimaryOwner(record.owner)));
      output->set_module(encodeDeclarationId(record.module));
    }
  }

  /** Export template members under the primary class that received them.
   * Uninstantiated methods can still carry their original partial owner.
   * @param owner Source owner local ID, possibly an emptied partial
   * declaration.
   * @return Primary class local ID, or the unchanged owner for other members.
   */
  DeclarationId getPrimaryOwner(DeclarationId owner) const {
    const auto partial = partialClassTargets_.find(owner);
    return partial == partialClassTargets_.end() ? owner : partial->second;
  }

  /** Encode a declaration's persistent ID, preserving absent owner/module
   * links. */
  std::string encodeDeclarationId(DeclarationId id) const {
    return id ? PersistentDeclarationId::fromDeclaration(id, declarations_)
                    .encoding()
              : std::string{};
  }

  AnalysisContext& context_;
  const DeclarationRegistry& declarations_;
  ExportRecords records_;
  ASTSerializer serializer_;
  const std::string& bundleHash_;
  std::vector<moon::ModuleMetadata> modules_;
  std::map<std::pair<std::string, sun::support::SourceFileId>, size_t> entries_;
  /** Merged partial local IDs mapped to their primary class local IDs. */
  std::map<DeclarationId, DeclarationId> partialClassTargets_;
};

}  // namespace

std::vector<moon::ModuleMetadata> prepareLibraryMetadata(
    const BlockExprAST& program, AnalysisContext& context,
    const program::SemanticUnit& semanticUnit, const std::string& bundleHash) {
  return LibraryMetadataBuilder(context, semanticUnit, bundleHash)
      .build(program);
}

}  // namespace sun::moon_bundling
