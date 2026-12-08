/** @file Resolved declarations and retained generic inputs. */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "semantic_analysis/declaration_table.h"
#include "semantic_analysis/program/source.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Retains the existing declaration categories and artifact identity rules. */
using DeclarationKind = semantic_analysis::DeclarationKind;

/** Explains why a declaration may legitimately have no executable body. */
enum class DefinitionKind { Data, Executable, Imported, Template };

/** Owned serialized template syntax and its resolved declaration environment.
 * Syntax bytes use the existing Moon AST serialization, not a new wire format.
 * Executable consumers never decode this builder/export-only payload.
 */
struct TemplateRecord {
  /** Template syntax encoded in the existing Moon AST format. */
  std::string serializedSyntax;
  /** Declarations available when resolving the template. */
  std::vector<DeclarationId> environment;
};

/** Generic instance identity retains the unresolved versus empty pack
 * distinction. */
struct Specialization {
  /** Generic declaration from which this instance was created. */
  DeclarationId origin;
  /** Enclosing instance for a nested specialization, or an absent ID. */
  DeclarationId enclosing;
  /** Concrete type arguments in template parameter order. */
  std::vector<TypeId> arguments;
  /** Pack arguments; absent and resolved-empty packs have distinct identities.
   */
  std::optional<std::vector<TypeId>> variadic;
  /** Compare all specialization inputs, including absent versus empty packs. */
  bool operator==(const Specialization&) const = default;
};

/** A declaration with no mutable syntax or semantic type back references. */
struct DeclarationRecord {
  /** Language role, such as a function, class, field or variable. */
  DeclarationKind kind = DeclarationKind::Variable;
  /** Declaration name used for lookup and display. */
  std::string name;
  /** Containing declaration, or an absent ID for a top-level declaration. */
  DeclarationId owner;
  /** Logical module containing this declaration, if any. */
  DeclarationId module;
  /** Artifact identity that remains meaningful across compilation sessions. */
  std::optional<semantic_analysis::PortableDeclarationKey> portableKey;
  /** Identity of the owning Moon bundle, when assigned. */
  std::string bundleHash;
  /** Linker symbol spelling, when this declaration has an external symbol. */
  std::string externalSymbol;
  /** Resolved language type, or callable signature for a function. */
  TypeId type;
  /** Whether this is data, executable code, an import or a generic template. */
  DefinitionKind definition = DefinitionKind::Data;
  /** Root block of the executable body, or an absent ID when there is none. */
  NodeId body;
  /** Source locations and instance contexts contributing to this declaration.
   */
  std::vector<SourceOrigin> origins;
  /** Retained syntax and environment when this declaration is a template. */
  std::optional<TemplateRecord> generic;
  /** Generic origin and arguments when this declaration is a concrete instance.
   */
  std::optional<Specialization> specialization;
};

}  // namespace sun::semantic_analysis::program
