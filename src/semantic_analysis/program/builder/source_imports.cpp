/** @file Completes semantic contracts for imported declarations on first use.
 */
#include <set>

#include "ast/class_definition_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/function_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/variable_creation_ast.h"
#include "llvm/ADT/ScopeExit.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/declarations/callable_declaration_record.h"
#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/declarations/enum_declaration_record.h"
#include "semantic_analysis/program/declarations/function_declaration_record.h"
#include "semantic_analysis/program/declarations/interface_declaration_record.h"
#include "semantic_analysis/program/declarations/module_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/semantic_context.h"
#include "semantic_analysis/semantic_scope.h"
#include "support/error.h"

/** Resolves source and imported declarations into owned semantic records. */
namespace sun::semantic_analysis::program {

bool SemanticUnitBuilder::needsSemanticBody(DeclarationId id) const {
  return !constructionEnabled() || !isImportedDeclaration(id) ||
         construction_.declarations.contains(id);
}

bool SemanticUnitBuilder::isImportedDeclaration(DeclarationId id) const {
  while (id) {
    if (construction_.importedRoots.contains(id)) {
      return true;
    }
    const auto& record =
        sourceContext().declarationRegistry().getDeclarationRecord(id);
    id = record.owner ? record.owner : record.module;
  }
  return false;
}

program::CallableDeclarationRecord& SemanticUnitBuilder::semanticFunction(
    DeclarationId id) {
  if (!construction_.functions.contains(id)) {
    ensureImportedDeclaration(id);
    if (!construction_.functions.contains(id)) {
      support::logAndThrowError(
          "Missing collected callable declaration record");
    }
  }
  return mutableDeclaration<program::CallableDeclarationRecord>(id);
}

void SemanticUnitBuilder::ensureImportedDeclaration(DeclarationId id) {
  if (!constructionEnabled() || !id || !isImportedDeclaration(id) ||
      sourceContext().state().resolvingSpecializations.contains(id) ||
      construction_.completedImports.contains(id) ||
      !construction_.completingImports.insert(id).second) {
    return;
  }
  auto finish =
      llvm::make_scope_exit([&] { construction_.completingImports.erase(id); });
  const auto& identity =
      sourceContext().declarationRegistry().getDeclarationRecord(id);
  const auto& identitySource =
      sourceContext().declarationRegistry().getSourceDeclaration(id);
  const auto* syntax = identitySource.astNode;
  if (!syntax && identitySource.specialization) {
    syntax = sourceContext()
                 .declarationRegistry()
                 .getSourceDeclaration(identitySource.specialization->source)
                 .astNode;
  }
  if (identitySource.specialization &&
      sourceContext().declarationRegistry().getSourceKind(id) ==
          DeclarationKind::Class) {
    if (auto instance = sourceContext().state().classes.find(
            identitySource.specialization->source, id)) {
      syntax = instance.get();
    }
  }
  if (sourceContext().declarationRegistry().getSourceKind(id) ==
      DeclarationKind::Module) {
    reserveSemanticDeclaration(id);
    if (this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(
          id, mutableDeclaration<program::ModuleDeclarationRecord>(id));
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Class) {
    const auto* definition =
        dynamic_cast<const ast::ClassDefinitionAST*>(syntax);
    if (definition && definition->isGeneric() &&
        !identitySource.specialization) {
      auto* scope = sourceContext().lookupModuleScope(identity.module);
      SemanticContext::ScopeSwitchGuard restore(
          sourceContext(), scope ? scope : sourceContext().scope());
      beginDeclarationConstruction(*definition, true);
    } else {
      const auto selected = sourceContext().types()->getClass(id);
      constructClassDefinition(selected, definition);
      for (const auto& member : selected->getMethods()) {
        ensureImportedDeclaration(member.declarationId);
      }
      completeClassContracts(id);
      if (this->state(id) != program::RecordState::Complete) {
        this->defineDeclaration(
            id, mutableDeclaration<program::ClassDeclarationRecord>(id));
      }
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Interface) {
    const auto* definition =
        dynamic_cast<const ast::InterfaceDefinitionAST*>(syntax);
    if (!definition) {
      support::logAndThrowError("Imported interface has no source contract");
    }
    if (definition->isGeneric() && !identitySource.specialization) {
      beginDeclarationConstruction(*definition, true);
    } else {
      const auto selected = sourceContext().types()->getInterface(id);
      constructInterfaceDefinition(selected, *definition);
      for (const auto& member : selected->getMethods()) {
        ensureImportedDeclaration(member.declarationId);
      }
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Enum) {
    const auto* definition =
        dynamic_cast<const ast::EnumDefinitionAST*>(syntax);
    if (definition && definition->isGeneric() &&
        !identitySource.specialization) {
      beginDeclarationConstruction(*definition, true);
    } else {
      completeEnum(sourceContext().types()->getEnum(id));
    }
  } else if (sourceContext().declarationRegistry().getSourceKind(id) ==
             DeclarationKind::Function) {
    const auto* function = dynamic_cast<const ast::FunctionAST*>(syntax);
    if (!function) {
      support::logAndThrowError("Imported function has no source signature");
    }
    const auto& proto = function->getProto();
    FunctionInfo signature;
    if (!sourceContext().state().prototypes.isTemplate(proto)) {
      signature.returnType =
          sourceContext().state().prototypes.get(proto).getResolvedReturnType();
      signature.paramTypes =
          sourceContext().state().prototypes.get(proto).getResolvedParamTypes();
    }
    signature.declarationId = id;
    signature.canThrow = proto.canThrow();
    signature.isCExtern = function->isCExtern();
    beginFunctionDeclarationConstruction(*function, signature);
    auto& record = mutableDeclaration<program::FunctionDeclarationRecord>(id);
    if (record.definition != program::DefinitionKind::Template &&
        record.definition != program::DefinitionKind::Executable &&
        this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(id, record);
    }
  } else if (const auto* variable =
                 dynamic_cast<const ast::VariableCreationAST*>(syntax);
             variable && (variable->isPrecompiled() || variable->isCExtern())) {
    constructVariable(*variable,
                      sourceContext().expressionFacts().get(*variable));
  } else if (identity.owner) {
    ensureImportedDeclaration(identity.owner);
  }
  if (construction_.classTemplates.contains(id)) {
    this->defineDeclaration(
        id, mutableDeclaration<program::ClassDeclarationRecord>(id));
  } else if (construction_.interfaceTemplates.contains(id)) {
    this->defineDeclaration(
        id, mutableDeclaration<program::InterfaceDeclarationRecord>(id));
  } else if (construction_.enumTemplates.contains(id)) {
    this->defineDeclaration(
        id, mutableDeclaration<program::EnumDeclarationRecord>(id));
  } else if (auto function = construction_.functions.find(id);
             function != construction_.functions.end() &&
             mutableDeclaration<CallableDeclarationRecord>(*function)
                     .definition == program::DefinitionKind::Template) {
    this->defineDeclaration(
        id, mutableDeclaration<CallableDeclarationRecord>(*function));
  }
  construction_.completedImports.insert(id);
}

void SemanticUnitBuilder::completeClassContracts(DeclarationId id) {
  if (!constructionEnabled() || !construction_.classDefinitions.contains(id) ||
      sourceContext().state().resolvingSpecializations.contains(id)) {
    return;
  }
  const auto selected = sourceContext().types()->getClass(id);
  auto& record = mutableDeclaration<program::ClassDeclarationRecord>(id);
  record.destructor = selected->deinitializer
                          ? reserveSemanticDeclaration(selected->deinitializer)
                          : DeclarationId{};
  ensureImportedDeclaration(record.destructor);
  record.interfaces.clear();
  record.interfaceMethods.clear();
  std::set<DeclarationId> requirements;
  for (auto interface : selected->getImplementedInterfaces()) {
    record.interfaces.push_back(
        type(sourceContext().types()->getInterface(interface)));
    for (const auto& method :
         sourceContext().types()->getInterface(interface)->getMethods()) {
      if (!method.isGeneric() &&
          requirements.insert(method.declarationId).second) {
        ensureImportedDeclaration(method.declarationId);
        const auto implementation =
            selected->getInterfaceMethod(method.declarationId);
        ensureImportedDeclaration(implementation);
        record.interfaceMethods.emplace_back(
            reserveSemanticDeclaration(method.declarationId),
            reserveSemanticDeclaration(implementation));
      }
    }
  }
}

}  // namespace sun::semantic_analysis::program
