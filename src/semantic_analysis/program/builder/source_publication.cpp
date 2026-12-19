/** @file Completes source records and retains source mappings for publication.
 */
#include <memory>
#include <optional>
#include <vector>

#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/program/builder/semantic_unit_builder.h"
#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/program/declarations/definition_kind.h"
#include "semantic_analysis/program/declarations/enum_declaration_record.h"
#include "semantic_analysis/program/declarations/interface_declaration_record.h"
#include "semantic_analysis/program/declarations/module_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/dereference_node.h"
#include "semantic_analysis/program/nodes/field_node.h"
#include "semantic_analysis/program/nodes/function_value_node.h"
#include "semantic_analysis/program/nodes/load_node.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program/semantic_snapshot.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/semantic_context.h"
#include "support/error.h"

/** Completes checked source records without running semantic analysis. */
namespace sun::semantic_analysis::program {

DeclarationId SemanticUnitBuilder::selectedDeclaration(
    program::SemanticNodeId id) {
  const auto node = this->getNode(id);
  if (const auto* storage =
          dynamic_cast<const program::StorageNode*>(node.get())) {
    return storage->declaration;
  }
  if (const auto* field = dynamic_cast<const program::FieldNode*>(node.get())) {
    return field->field;
  }
  if (const auto* function =
          dynamic_cast<const program::FunctionValueNode*>(node.get())) {
    return function->function;
  }
  if (const auto* call = dynamic_cast<const program::CallNode*>(node.get())) {
    return call->callee;
  }
  if (const auto* load = dynamic_cast<const program::LoadNode*>(node.get())) {
    return selectedDeclaration(load->storage);
  }
  if (const auto* convert =
          dynamic_cast<const program::ConvertNode*>(node.get())) {
    return selectedDeclaration(convert->value);
  }
  if (const auto* dereference =
          dynamic_cast<const program::DereferenceNode*>(node.get())) {
    return selectedDeclaration(dereference->reference);
  }
  return {};
}

void SemanticUnitBuilder::retainSourceValues() {
  for (const auto& [syntax, source] : construction_.origins) {
    program::SourceValue value{source, {}, {}};
    if (auto found = construction_.nodes.find(syntax);
        found != construction_.nodes.end()) {
      value.type = this->getNode(found->second)->type;
      value.target = selectedDeclaration(found->second);
    }
    if (auto found = construction_.places.find(syntax);
        found != construction_.places.end()) {
      if (!value.type) {
        value.type = this->getNode(found->second)->type;
      }
      if (!value.target) {
        value.target = selectedDeclaration(found->second);
      }
    }
    if (auto found = construction_.literals.find(syntax);
        found != construction_.literals.end()) {
      value.type = found->second.type;
    }
    if (auto found = construction_.functionValues.find(syntax);
        found != construction_.functionValues.end()) {
      const auto function = construction_.functions.find(found->second);
      if (function != construction_.functions.end()) {
        value.type =
            mutableDeclaration<CallableDeclarationRecord>(*function).type;
        value.target = reserveSemanticDeclaration(found->second);
      }
    }
    if (value.type || value.target) {
      this->addSourceValue(value);
    }
  }
}

std::unique_ptr<const program::SemanticUnit>
SemanticUnitBuilder::finishProgramConstruction() {
  for (auto id : construction_.modules) {
    auto& record = mutableDeclaration<program::ModuleDeclarationRecord>(id);
    if (this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(reserveSemanticDeclaration(id), record);
    }
  }
  std::optional<std::vector<DeclarationId>> templateEnvironment;
  /** Complete a template with the source declarations visible at module scope.
   * For example, a generic function retains globals needed by later instances.
   * @param id Identity of the unfinished template.
   * @param record Template record to complete.
   */
  const auto completeTemplate = [&](DeclarationId id, auto& record) {
    if (!templateEnvironment) {
      templateEnvironment.emplace();
      const auto& registry = sourceContext().declarationRegistry();
      for (auto source : construction_.declarations) {
        const auto& identity = registry.getDeclarationRecord(source);
        if (!identity.owner || registry.getSourceKind(identity.owner) ==
                                   semantic_analysis::DeclarationKind::Module) {
          templateEnvironment->push_back(source);
        }
      }
    }
    auto& environment = record.generic->environment;
    environment.insert(environment.end(), templateEnvironment->begin(),
                       templateEnvironment->end());
    this->defineDeclaration(reserveSemanticDeclaration(id), record);
  };
  for (auto id : construction_.functions) {
    auto& record = mutableDeclaration<program::CallableDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    if (record.definition == program::DefinitionKind::Contract ||
        record.definition == program::DefinitionKind::Imported ||
        record.definition == program::DefinitionKind::Foreign) {
      const auto declaration = reserveSemanticDeclaration(id);
      if (this->state(declaration) == program::RecordState::Reserved) {
        this->defineDeclaration(declaration, record);
      }
      continue;
    }
    if (record.definition != program::DefinitionKind::Template) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.interfaceTemplates) {
    auto& record = mutableDeclaration<program::InterfaceDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.enumTemplates) {
    auto& record = mutableDeclaration<program::EnumDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.classTemplates) {
    auto& record = mutableDeclaration<program::ClassDeclarationRecord>(id);
    if (this->state(id) == program::RecordState::Complete) {
      continue;
    }
    completeTemplate(id, record);
  }
  for (auto id : construction_.classDefinitions) {
    auto& record = mutableDeclaration<program::ClassDeclarationRecord>(id);
    if (this->state(id) != program::RecordState::Complete) {
      this->defineDeclaration(id, record);
    }
  }
  for (auto source : construction_.declarations) {
    const auto& identity =
        sourceContext().declarationRegistry().getDeclarationRecord(source);
    if (this->state(source) != program::RecordState::Complete) {
      support::logAndThrowError("Incomplete semantic declaration: " +
                                identity.name);
    }
  }
  retainSourceValues();
  return this->publish();
}

std::unique_ptr<const program::SemanticSnapshot>
SemanticUnitBuilder::takeConstructionSnapshot() {
  retainSourceValues();
  return this->takeSnapshot();
}

}  // namespace sun::semantic_analysis::program
