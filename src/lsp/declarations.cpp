// declarations.cpp — Node lookup and declaration resolution for the language
// server

#include "lsp/declarations.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ast/ast_children.h"
#include "ast/ast_common.h"
#include "ast/block_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/member_access_ast.h"
#include "ast/member_assignment_ast.h"
#include "ast/module_ast.h"
#include "ast/prototype_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/type_annotation.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "lsp/name_ranges.h"
#include "lsp/semantic_queries.h"
#include "semantic_analysis/program/declarations/declaration_kind.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/source.h"
#include "semantic_analysis/program/type.h"
#include "support/source_location.h"
#include "support/source_manager.h"
#include "support/sun_path.h"

using sun::ast::ASTNodeType;
using sun::ast::BlockExprAST;
using sun::ast::ClassDefinitionAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::forEachChild;
using sun::ast::ForInExprAST;
using sun::ast::FunctionAST;
using sun::ast::InterfaceDefinitionAST;
using sun::ast::PrototypeAST;
using sun::ast::VariableCreationAST;
using sun::ast::VariableReferenceAST;
using sun::support::SourceLocation;

/** Provides compiler-backed editor features through the language server
 * protocol. */
namespace sun::lsp {

/** Converts a path to the normalized form used for document comparisons. */
std::string normalizePath(const std::string& path) {
  try {
    if (std::filesystem::exists(path)) {
      return std::filesystem::canonical(path).string();
    }
    // Bundles record paths relative to their source entrypoint. Look for
    // installed sources and the standard library's source directory without
    // making the bundle depend on the machine that built it.
    if (std::filesystem::path(path).is_relative()) {
      auto roots = sun::support::SunPath::getPaths();
      auto installed = sun::support::SunPath::systemInstallDirs();
      roots.insert(roots.end(), installed.begin(), installed.end());
      for (const auto& root : roots) {
        for (const auto& candidate : {root / path, root / "stdlib" / path}) {
          if (std::filesystem::is_regular_file(candidate)) {
            return std::filesystem::canonical(candidate).string();
          }
        }
      }
    }
  } catch (const std::filesystem::filesystem_error&) {
  }
  return path;
}

/** Reports whether a source span contains the requested byte offset. */
bool spanContains(const SourceLocation& loc, int offset) {
  return loc.endOffset.has_value() && loc.offset <= offset &&
         offset < *loc.endOffset;
}

/** Returns the source text covered by a recorded span. */
std::string sliceSpan(const std::string& source, const SourceLocation& loc) {
  if (!loc.endOffset || loc.offset < 0 || *loc.endOffset < loc.offset ||
      static_cast<size_t>(*loc.endOffset) > source.size()) {
    return "";
  }
  return source.substr(loc.offset, *loc.endOffset - loc.offset);
}

// ---------------------------------------------------------------------------
// Locating the node under the cursor
// ---------------------------------------------------------------------------

bool NodeFinder::visit(const ExprAST& node) {
  if (node.getType() == ASTNodeType::MOON_SCOPE) {
    return false;
  }
  const SourceLocation& loc = node.getLocation();
  // A merged module keeps its first declaration's location, but its children
  // can come from other files or later declarations in the same file.
  bool isModule = node.getType() == ASTNodeType::MODULE;
  bool matchesFile = isDocumentFile(loc);
  bool hasSpan =
      matchesFile && loc.endOffset.has_value() && spanContains(loc, offset_);
  if (!isModule && (!matchesFile || (loc.endOffset && !hasSpan))) {
    return false;
  }
  if (hasSpan) {
    chain_.push_back(&node);
  }
  bool found = false;
  // Defaults live in class scope. Their analyzed copies are in constructor
  // prefixes, whose function spans do not cover the field declarations.
  if (node.getType() == ASTNodeType::CLASS_DEFINITION) {
    const auto& cls = static_cast<const ClassDefinitionAST&>(node);
    if (const auto* constructor = cls.getConstructor()) {
      const auto& function = *constructor->function;
      if (function.hasBody()) {
        for (size_t i = 0; !found && i < function.getFieldInitializerCount();
             ++i) {
          const auto& assignment =
              static_cast<const sun::ast::MemberAssignmentAST&>(
                  *function.getBody().getBody().at(i));
          found = visit(*assignment.getValue());
        }
      }
    }
  }
  forEachChild(node, [&](const ExprAST& child) {
    if (!found) {
      found = visit(child);
    }
  });
  return hasSpan || found;
}

bool NodeFinder::isDocumentFile(const SourceLocation& loc) {
  if (!loc.filePath) {
    return true;
  }
  auto cached = fileMatches_.find(*loc.filePath);
  if (cached != fileMatches_.end()) {
    return cached->second;
  }
  bool matches = *loc.filePath == documentPath_ ||
                 normalizePath(*loc.filePath) == documentPath_;
  fileMatches_.emplace(*loc.filePath, matches);
  return matches;
}

/** Finds the original syntax node and ancestor chain at a document offset. */
std::optional<Target> locate(const BlockExprAST& program,
                             const std::string& documentPath, int offset) {
  NodeFinder finder(documentPath, offset);
  finder.visit(program);
  if (finder.chain().empty()) {
    return std::nullopt;
  }
  return Target{finder.chain()};
}

// ---------------------------------------------------------------------------
// Finding the declaration behind a symbol
// ---------------------------------------------------------------------------

/** Reports whether the syntax-node kind introduces a declaration. */
bool isDefinition(ASTNodeType kind) {
  switch (kind) {
    case ASTNodeType::FUNCTION:
    case ASTNodeType::LAMBDA:
    case ASTNodeType::CLASS_DEFINITION:
    case ASTNodeType::INTERFACE_DEFINITION:
    case ASTNodeType::ENUM_DEFINITION:
    case ASTNodeType::VARIABLE_CREATION:
    case ASTNodeType::REFERENCE_CREATION:
    case ASTNodeType::FOR_IN_LOOP:
    case ASTNodeType::DECLARE_TYPE:
      return true;
    default:
      return false;
  }
}

/** Returns the unqualified name introduced by a declaration node. */
std::string declarationName(const ExprAST& node) {
  switch (node.getType()) {
    case ASTNodeType::FUNCTION:
      return static_cast<const FunctionAST&>(node).getProto().getName();
    case ASTNodeType::CLASS_DEFINITION:
      return static_cast<const ClassDefinitionAST&>(node).getName();
    case ASTNodeType::INTERFACE_DEFINITION:
      return static_cast<const InterfaceDefinitionAST&>(node).getName();
    case ASTNodeType::ENUM_DEFINITION:
      return static_cast<const EnumDefinitionAST&>(node).getName();
    case ASTNodeType::VARIABLE_CREATION:
      return static_cast<const VariableCreationAST&>(node).getName();
    case ASTNodeType::REFERENCE_CREATION:
      return static_cast<const sun::ast::ReferenceCreationAST&>(node).getName();
    case ASTNodeType::DECLARE_TYPE: {
      const auto& decl = static_cast<const sun::ast::DeclareTypeAST&>(node);
      return decl.hasAlias() ? decl.getAliasName() : "";
    }
    default:
      return "";
  }
}

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * Comment stored on a declaration node (see doc_comments.h)
 */
std::string storedDoc(const ExprAST& node) {
  switch (node.getType()) {
    case ASTNodeType::FUNCTION:
      return static_cast<const FunctionAST&>(node).getProto().getDoc();
    case ASTNodeType::CLASS_DEFINITION:
      return static_cast<const ClassDefinitionAST&>(node).getDoc();
    case ASTNodeType::INTERFACE_DEFINITION:
      return static_cast<const InterfaceDefinitionAST&>(node).getDoc();
    case ASTNodeType::ENUM_DEFINITION:
      return static_cast<const EnumDefinitionAST&>(node).getDoc();
    case ASTNodeType::VARIABLE_CREATION:
      return static_cast<const VariableCreationAST&>(node).getDoc();
    default:
      return "";
  }
}

/**
 * Walks module-level declarations (through modules and moon stubs)
 */
void forEachDeclaration(const ExprAST& node,
                        const std::function<void(const ExprAST&)>& fn) {
  switch (node.getType()) {
    case ASTNodeType::BLOCK:
    case ASTNodeType::MODULE:
    case ASTNodeType::MOON_SCOPE:
      forEachChild(
          node, [&](const ExprAST& child) { forEachDeclaration(child, fn); });
      break;
    default:
      fn(node);
      break;
  }
}

/** Find original syntax by source location without consulting analysis
 * annotations. */
const ExprAST* syntaxAt(const ExprAST& node,
                        const sun::support::SourceLocation& source) {
  const auto& position = node.getLocation();
  if (position.filePath == source.filePath &&
      position.offset == source.offset &&
      position.endOffset.value_or(position.offset) ==
          source.endOffset.value_or(source.offset)) {
    return &node;
  }
  const ExprAST* found = nullptr;
  forEachChild(node, [&](const ExprAST& child) {
    if (!found) {
      found = syntaxAt(child, source);
    }
  });
  return found;
}

}  // namespace

/** Extracts declaration information from a syntax node. */
Declaration declarationOf(const ExprAST& node) {
  Declaration declaration{node.getLocation(), storedDoc(node), &node,
                          declarationName(node)};
  // A method loaded from a bundle has no span of its own, only its
  // signature's
  if (node.getType() == ASTNodeType::FUNCTION &&
      !declaration.location.endOffset) {
    const SourceLocation& proto =
        static_cast<const FunctionAST&>(node).getProto().getLocation();
    if (proto.endOffset) {
      declaration.location = proto;
    }
  }
  return declaration;
}

/** Find a module-level declaration by its written name and optional module
 * path. */
const ExprAST* findDeclaration(const BlockExprAST& program,
                               const std::string& name) {
  const ExprAST* found = nullptr;
  std::function<void(const ExprAST&, const std::string&)> visit;
  visit = [&](const ExprAST& node, const std::string& prefix) {
    if (found) {
      return;
    }
    std::string path = prefix;
    if (const auto* module = dynamic_cast<const sun::ast::ModuleAST*>(&node)) {
      path += module->getName() + ".";
    }
    if (node.getType() == ASTNodeType::BLOCK ||
        node.getType() == ASTNodeType::MODULE ||
        node.getType() == ASTNodeType::MOON_SCOPE) {
      forEachChild(node, [&](const ExprAST& child) { visit(child, path); });
    } else if (declarationName(node) == name ||
               path + declarationName(node) == name) {
      found = &node;
    }
  };
  visit(program, "");
  return found;
}

std::optional<Declaration> semanticDeclaration(const BlockExprAST& program,
                                               const SemanticQueries& queries,
                                               semantic::DeclarationId id) {
  const auto* record = queries.declaration(id);
  if (!record) {
    return std::nullopt;
  }
  if (record->getKind() == semantic::DeclarationKind::Field ||
      record->getKind() == semantic::DeclarationKind::Variant) {
    auto owner = semanticDeclaration(program, queries, record->owner);
    if (owner && owner->node) {
      if (auto member = findMember(*owner->node, record->name)) {
        return member;
      }
    }
  }
  if (record->specialization) {
    if (auto original = semanticDeclaration(program, queries,
                                            record->specialization->origin)) {
      return original;
    }
  }
  if (record->origins.empty()) {
    return std::nullopt;
  }
  const auto& source = queries.source(record->origins.front().syntax);
  const auto* syntax = syntaxAt(program, source);
  if (syntax && declarationName(*syntax) == record->name) {
    return declarationOf(*syntax);
  }
  return Declaration{source, "", syntax, record->name};
}

const ExprAST* findTypeDefinition(const BlockExprAST& program,
                                  const SemanticQueries& queries,
                                  semantic::TypeId id) {
  const auto* type = queries.type(id);
  while (type && type->kind == semantic::TypeKind::Reference) {
    type = queries.type(type->element);
  }
  if (!type || type->kind != semantic::TypeKind::Nominal) {
    return nullptr;
  }
  auto declaration = semanticDeclaration(program, queries, type->declaration);
  return declaration ? declaration->node : nullptr;
}

/** Finds a named member in a type definition. */
std::optional<Declaration> findMember(const ExprAST& definition,
                                      const std::string& member) {
  switch (definition.getType()) {
    case ASTNodeType::CLASS_DEFINITION: {
      const auto& cls = static_cast<const ClassDefinitionAST&>(definition);
      for (const auto& method : cls.getMethods()) {
        if (method.function &&
            method.function->getProto().getName() == member) {
          return declarationOf(*method.function);
        }
      }
      for (const auto& field : cls.getFields()) {
        if (field.name == member) {
          return Declaration{field.location, field.doc, nullptr, field.name};
        }
      }
      return std::nullopt;
    }
    case ASTNodeType::INTERFACE_DEFINITION: {
      const auto& iface =
          static_cast<const InterfaceDefinitionAST&>(definition);
      for (const auto& method : iface.getMethods()) {
        if (method.function &&
            method.function->getProto().getName() == member) {
          return declarationOf(*method.function);
        }
      }
      for (const auto& field : iface.getFields()) {
        if (field.name == member) {
          return Declaration{field.location, field.doc, nullptr, field.name};
        }
      }
      return std::nullopt;
    }
    case ASTNodeType::ENUM_DEFINITION: {
      const auto& enumDef = static_cast<const EnumDefinitionAST&>(definition);
      for (const auto& variant : enumDef.getVariants()) {
        if (variant.name == member) {
          return Declaration{variant.location, variant.doc, nullptr,
                             variant.name};
        }
      }
      return std::nullopt;
    }
    default:
      return std::nullopt;
  }
}

/** Searches enclosing lexical scopes for a local declaration. */
std::optional<Declaration> findLocalDeclaration(
    const std::vector<const ExprAST*>& chain, const ExprAST& node,
    const std::string& name) {
  int offset = node.getLocation().offset;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    const ExprAST& ancestor = **it;
    if (ancestor.getType() == ASTNodeType::BLOCK) {
      const ExprAST* latest = nullptr;
      for (const auto& stmt :
           static_cast<const BlockExprAST&>(ancestor).getBody()) {
        if (!stmt || stmt->getLocation().offset >= offset) {
          continue;
        }
        if (stmt->getType() == ASTNodeType::VARIABLE_CREATION &&
            static_cast<const VariableCreationAST&>(*stmt).getName() == name) {
          latest = stmt.get();
        } else if (stmt->getType() == ASTNodeType::REFERENCE_CREATION &&
                   static_cast<const sun::ast::ReferenceCreationAST&>(*stmt)
                           .getName() == name) {
          latest = stmt.get();
        }
      }
      if (latest) {
        return declarationOf(*latest);
      }
    } else if (ancestor.getType() == ASTNodeType::FOR_IN_LOOP) {
      if (static_cast<const ForInExprAST&>(ancestor).getLoopVar() == name) {
        return Declaration{ancestor.getLocation(), "", &ancestor, name};
      }
    } else if (ancestor.getType() == ASTNodeType::MATCH) {
      // A payload binding is visible in its own arm's body
      for (const auto& arm :
           static_cast<const sun::ast::MatchExprAST&>(ancestor).getArms()) {
        if (!arm.body || !spanContains(arm.body->getLocation(), offset)) {
          continue;
        }
        for (const auto& binding : arm.bindings) {
          if (!binding.isWildcard && binding.name == name) {
            return Declaration{binding.location, "", &ancestor, name};
          }
        }
      }
    } else if (ancestor.getType() == ASTNodeType::FOR_LOOP) {
      // `for (var i = 0; ...)`: the loop's own variable
      const ExprAST* init =
          static_cast<const sun::ast::ForExprAST&>(ancestor).getInit();
      if (init && init->getType() == ASTNodeType::VARIABLE_CREATION &&
          init->getLocation().offset < offset &&
          static_cast<const VariableCreationAST&>(*init).getName() == name) {
        return declarationOf(*init);
      }
    } else if (ancestor.getType() == ASTNodeType::FUNCTION ||
               ancestor.getType() == ASTNodeType::LAMBDA) {
      // Parameters have no declaration of their own to document
      const PrototypeAST& proto =
          ancestor.getType() == ASTNodeType::FUNCTION
              ? static_cast<const FunctionAST&>(ancestor).getProto()
              : static_cast<const sun::ast::LambdaAST&>(ancestor).getProto();
      for (const auto& arg : proto.getArgs()) {
        if (arg.first == name) {
          return std::nullopt;
        }
      }
    }
  }
  return std::nullopt;
}

/** Resolves the named member on the receiver's type. */
std::optional<Declaration> findMemberDeclaration(const BlockExprAST& program,
                                                 const SemanticQueries& queries,
                                                 const ExprAST& object,
                                                 const std::string& member) {
  const auto objectType = queries.typeAt(object.getLocation());
  if (!objectType) {
    // A match pattern's object is never typed: `Shape.Circle(r)` names the
    // enum directly
    if (object.getType() != ASTNodeType::VARIABLE_REFERENCE) {
      return std::nullopt;
    }
    const auto& ref = static_cast<const VariableReferenceAST&>(object);
    const ExprAST* definition = findDeclaration(program, ref.getName());
    if (!definition) {
      return std::nullopt;
    }
    return findMember(*definition, member);
  }
  if (queries.type(objectType)->kind == semantic::TypeKind::Module) {
    // `m.f`: the analyzer recorded which module's `f` was meant
    if (const ExprAST* decl = findDeclaration(program, member)) {
      return declarationOf(*decl);
    }
    return std::nullopt;
  }
  const ExprAST* definition = findTypeDefinition(program, queries, objectType);
  if (!definition) {
    return std::nullopt;
  }
  return findMember(*definition, member);
}

/** Resolves the declaration referenced by a node in its enclosing scopes. */
std::optional<Declaration> findDeclarationOf(
    const BlockExprAST& program, const SemanticQueries& queries,
    const std::vector<const ExprAST*>& chain, const ExprAST& node) {
  if (node.getType() != ASTNodeType::THIS) {
    if (const auto* value = queries.valueAt(node.getLocation())) {
      if (auto declaration =
              semanticDeclaration(program, queries, value->target)) {
        return declaration;
      }
    }
  }
  switch (node.getType()) {
    case ASTNodeType::VARIABLE_REFERENCE: {
      const auto& ref = static_cast<const VariableReferenceAST&>(node);
      if (auto local = findLocalDeclaration(chain, node, ref.getName())) {
        return local;
      }
      if (const ExprAST* decl = findDeclaration(program, ref.getName())) {
        return declarationOf(*decl);
      }
      return std::nullopt;
    }
    case ASTNodeType::GENERIC_CALL: {
      const auto& call = static_cast<const sun::ast::GenericCallAST&>(node);
      if (const ExprAST* decl =
              findDeclaration(program, call.getFunctionName())) {
        return declarationOf(*decl);
      }
      return std::nullopt;
    }
    case ASTNodeType::CALL:
      return findDeclarationOf(
          program, queries, chain,
          *static_cast<const sun::ast::CallExprAST&>(node).getCallee());
    case ASTNodeType::THIS: {
      for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        if ((*it)->getType() == ASTNodeType::CLASS_DEFINITION) {
          return declarationOf(**it);
        }
      }
      return std::nullopt;
    }
    case ASTNodeType::MEMBER_ACCESS: {
      const auto& access = static_cast<const sun::ast::MemberAccessAST&>(node);
      if (!access.getObject()) {
        return std::nullopt;
      }
      return findMemberDeclaration(program, queries, *access.getObject(),
                                   access.getMemberName());
    }
    case ASTNodeType::MEMBER_ASSIGNMENT: {
      const auto& assignment =
          static_cast<const sun::ast::MemberAssignmentAST&>(node);
      if (!assignment.getObject()) {
        return std::nullopt;
      }
      return findMemberDeclaration(program, queries, *assignment.getObject(),
                                   assignment.getMemberName());
    }
    default:
      return std::nullopt;
  }
}

/** Loads declaration source, reusing the open document text when possible. */
std::string sourceFor(const SourceLocation& declaration,
                      const std::string& documentPath,
                      const std::string& documentSource) {
  if (!declaration.filePath) {
    return documentSource;
  }
  const std::string& path = *declaration.filePath;
  if (path == documentPath || normalizePath(path) == documentPath) {
    return documentSource;
  }
  if (auto registered =
          sun::support::SourceManager::instance().getSource(path)) {
    return *registered;
  }
  if (auto registered = sun::support::SourceManager::instance().getSource(
          normalizePath(path))) {
    return *registered;
  }
  return "";
}

// ---------------------------------------------------------------------------
// Type names written in annotations
// ---------------------------------------------------------------------------

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * Innermost annotation containing the offset (type arguments, element and
 * function types nest inside the outer one), or null
 */
const sun::ast::TypeAnnotation* annotationAt(
    const sun::ast::TypeAnnotation& annotation, int offset) {
  if (!spanContains(annotation.span, offset)) {
    return nullptr;
  }
  for (const auto& arg : annotation.typeArguments) {
    if (arg) {
      if (const sun::ast::TypeAnnotation* inner = annotationAt(*arg, offset)) {
        return inner;
      }
    }
  }
  for (const auto& param : annotation.paramTypes) {
    if (param) {
      if (const sun::ast::TypeAnnotation* inner =
              annotationAt(*param, offset)) {
        return inner;
      }
    }
  }
  if (annotation.elementType) {
    if (const sun::ast::TypeAnnotation* inner =
            annotationAt(*annotation.elementType, offset)) {
      return inner;
    }
  }
  if (annotation.returnType) {
    if (const sun::ast::TypeAnnotation* inner =
            annotationAt(*annotation.returnType, offset)) {
      return inner;
    }
  }
  return &annotation;
}

}  // namespace

/** Visits type annotations directly associated with a syntax node. */
void forEachAnnotation(const ExprAST& node, const AnnotationFn& fn) {
  auto visitProto = [&](const PrototypeAST& proto) {
    for (const auto& arg : proto.getArgs()) {
      fn(arg.second);
    }
    if (proto.hasReturnType()) {
      fn(*proto.getReturnType());
    }
    if (proto.hasVariadicTypeAnnotation()) {
      fn(proto.getVariadicTypeAnnotation());
    }
  };

  switch (node.getType()) {
    case ASTNodeType::FUNCTION:
      visitProto(static_cast<const FunctionAST&>(node).getProto());
      break;
    case ASTNodeType::LAMBDA:
      visitProto(static_cast<const sun::ast::LambdaAST&>(node).getProto());
      break;
    case ASTNodeType::VARIABLE_CREATION: {
      const auto& decl = static_cast<const VariableCreationAST&>(node);
      if (decl.hasTypeAnnotation()) {
        fn(*decl.getTypeAnnotation());
      }
      break;
    }
    case ASTNodeType::FOR_IN_LOOP:
      fn(static_cast<const ForInExprAST&>(node).getLoopVarType());
      break;
    case ASTNodeType::DECLARE_TYPE:
      fn(static_cast<const sun::ast::DeclareTypeAST&>(node)
             .getTypeAnnotation());
      break;
    case ASTNodeType::CLASS_DEFINITION: {
      const auto& cls = static_cast<const ClassDefinitionAST&>(node);
      for (const auto& field : cls.getFields()) {
        fn(field.type);
      }
      if (cls.getExceptionParent()) {
        fn(*cls.getExceptionParent());
      }
      for (const auto& iface : cls.getImplementedInterfaces()) {
        for (const auto& arg : iface.typeArguments) {
          fn(arg);
        }
      }
      break;
    }
    case ASTNodeType::INTERFACE_DEFINITION: {
      for (const auto& field :
           static_cast<const InterfaceDefinitionAST&>(node).getFields()) {
        fn(field.type);
      }
      break;
    }
    case ASTNodeType::ENUM_DEFINITION: {
      for (const auto& variant :
           static_cast<const EnumDefinitionAST&>(node).getVariants()) {
        for (const auto& payload : variant.payloadTypes) {
          fn(payload);
        }
      }
      break;
    }
    case ASTNodeType::GENERIC_CALL: {
      for (const auto& arg : static_cast<const sun::ast::GenericCallAST&>(node)
                                 .getTypeArguments()) {
        if (arg) {
          fn(*arg);
        }
      }
      break;
    }
    case ASTNodeType::MEMBER_ACCESS: {
      for (const auto& arg : static_cast<const sun::ast::MemberAccessAST&>(node)
                                 .getTypeArguments()) {
        if (arg) {
          fn(*arg);
        }
      }
      break;
    }

    default:
      break;
  }
}

/** Finds the type annotation covering the requested byte offset. */
const sun::ast::TypeAnnotation* annotationIn(const ExprAST& node, int offset) {
  const sun::ast::TypeAnnotation* hit = nullptr;
  forEachAnnotation(node, [&](const sun::ast::TypeAnnotation& annotation) {
    if (!hit) {
      hit = annotationAt(annotation, offset);
    }
  });
  return hit;
}

/** Resolves the type named by a source annotation. */
const ExprAST* findAnnotatedType(const BlockExprAST& program,
                                 const sun::ast::TypeAnnotation& annotation) {
  const sun::ast::TypeAnnotation* named = &annotation;
  while (named->elementType &&
         (named->baseName == "ref" || named->baseName == "raw_ptr" ||
          named->baseName == "static_ptr" || named->baseName == "ptr" ||
          named->baseName == "array")) {
    named = named->elementType.get();
  }
  std::string name = named->baseName;
  if (name.empty()) {
    return nullptr;
  }
  const ExprAST* decl = findDeclaration(program, name);
  if (!decl) {
    return nullptr;
  }
  switch (decl->getType()) {
    case ASTNodeType::CLASS_DEFINITION:
    case ASTNodeType::INTERFACE_DEFINITION:
    case ASTNodeType::ENUM_DEFINITION:
    case ASTNodeType::DECLARE_TYPE:
      return decl;
    default:
      return nullptr;
  }
}

// ---------------------------------------------------------------------------
// Resolving the symbol a node names
// ---------------------------------------------------------------------------

/** Finds a named parameter in the enclosing function signatures. */
std::optional<Declaration> findParameter(
    const std::vector<const ExprAST*>& chain, const std::string& name) {
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    const PrototypeAST* proto = prototypeOf(**it);
    if (proto && declaresParameter(*proto, name)) {
      return Declaration{(*it)->getLocation(), "", *it, name};
    }
  }
  return std::nullopt;
}

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * True when the offset lies in a definition's header, before its body
 */
bool inHeader(const ExprAST& node, int offset, const std::string& source) {
  size_t brace = source.find('{', node.getLocation().offset);
  return brace == std::string::npos || offset < static_cast<int>(brace);
}

/**
 * The parameter written at the offset in a function or lambda signature
 */
std::optional<Declaration> parameterUnder(const ExprAST& owner, int offset,
                                          const std::string& source) {
  const PrototypeAST* proto = prototypeOf(owner);
  if (!proto) {
    return std::nullopt;
  }
  std::vector<std::string> names = proto->getArgNames();
  if (proto->hasVariadicParam()) {
    names.push_back(proto->getVariadicParamName());
  }
  for (const auto& name : names) {
    std::optional<SourceLocation> range = parameterRange(owner, name, source);
    if (range && spanContains(*range, offset)) {
      return Declaration{owner.getLocation(), "", &owner, name};
    }
  }
  return std::nullopt;
}

}  // namespace

/** Finds a declaration introduced at the selected position within a node. */
std::optional<Declaration> ownDeclaration(const ExprAST& node, int offset,
                                          const std::string& source) {
  switch (node.getType()) {
    case ASTNodeType::CLASS_DEFINITION: {
      for (const auto& field :
           static_cast<const ClassDefinitionAST&>(node).getFields()) {
        if (spanContains(field.location, offset)) {
          return Declaration{field.location, "", nullptr, field.name};
        }
      }
      break;
    }
    case ASTNodeType::INTERFACE_DEFINITION: {
      for (const auto& field :
           static_cast<const InterfaceDefinitionAST&>(node).getFields()) {
        if (spanContains(field.location, offset)) {
          return Declaration{field.location, "", nullptr, field.name};
        }
      }
      break;
    }
    case ASTNodeType::ENUM_DEFINITION: {
      for (const auto& variant :
           static_cast<const EnumDefinitionAST&>(node).getVariants()) {
        if (spanContains(variant.location, offset)) {
          return Declaration{variant.location, "", nullptr, variant.name};
        }
      }
      break;
    }
    case ASTNodeType::MATCH: {
      for (const auto& arm :
           static_cast<const sun::ast::MatchExprAST&>(node).getArms()) {
        for (const auto& binding : arm.bindings) {
          if (!binding.isWildcard && spanContains(binding.location, offset)) {
            return Declaration{binding.location, "", &node, binding.name};
          }
        }
      }
      return std::nullopt;
    }

    case ASTNodeType::VARIABLE_CREATION:
    case ASTNodeType::REFERENCE_CREATION:
    case ASTNodeType::DECLARE_TYPE:
      return declarationOf(node);
    case ASTNodeType::LAMBDA:
      return parameterUnder(node, offset, source);
    case ASTNodeType::FUNCTION:
      if (auto parameter = parameterUnder(node, offset, source)) {
        return parameter;
      }
      break;
    case ASTNodeType::FOR_IN_LOOP:
      break;
    default:
      return std::nullopt;
  }
  if (declarationName(node).empty() &&
      node.getType() != ASTNodeType::FOR_IN_LOOP) {
    return std::nullopt;
  }
  if (!inHeader(node, offset, source)) {
    return std::nullopt;
  }
  if (node.getType() == ASTNodeType::FOR_IN_LOOP) {
    return Declaration{node.getLocation(), "", &node,
                       static_cast<const ForInExprAST&>(node).getLoopVar()};
  }
  return declarationOf(node);
}

/** Resolves a syntax node to the declaration it denotes. */
std::optional<Declaration> resolveSymbol(
    const BlockExprAST& program, const SemanticQueries& queries,
    const std::vector<const ExprAST*>& chain, const ExprAST& node) {
  std::string name;
  if (node.getType() == ASTNodeType::VARIABLE_REFERENCE) {
    name = static_cast<const VariableReferenceAST&>(node).getName();
  } else if (node.getType() == ASTNodeType::VARIABLE_ASSIGNMENT) {
    name = static_cast<const sun::ast::VariableAssignmentAST&>(node).getName();
  }
  if (name.empty()) {
    return findDeclarationOf(program, queries, chain, node);
  }
  if (auto local = findLocalDeclaration(chain, node, name)) {
    return local;
  }
  if (auto parameter = findParameter(chain, name)) {
    return parameter;
  }
  if (node.getType() == ASTNodeType::VARIABLE_REFERENCE) {
    return findDeclarationOf(program, queries, chain, node);
  }
  const ExprAST* decl = findDeclaration(program, name);
  if (!decl) {
    return std::nullopt;
  }
  return declarationOf(*decl);
}

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

/**
 * The field a struct literal names at the offset: `{ x: 1 }` names the `x`
 * of the literal's type
 */
std::optional<Declaration> findLiteralField(
    const BlockExprAST& program, const SemanticQueries& queries,
    const sun::ast::StructLiteralAST& literal, int offset,
    const std::string& source) {
  const auto type = queries.typeAt(literal.getLocation());
  if (!type) {
    return std::nullopt;
  }
  const ExprAST* definition = findTypeDefinition(program, queries, type);
  if (!definition) {
    return std::nullopt;
  }
  for (const auto& field : literal.getFields()) {
    int start = field.location.offset;
    int end = start + static_cast<int>(field.name.size());
    if (offset >= start && offset < end && textHas(source, start, field.name)) {
      return findMember(*definition, field.name);
    }
  }
  return std::nullopt;
}

}  // namespace

/** Resolves the declaration under a selected source position. */
std::optional<Declaration> declarationUnder(const BlockExprAST& program,
                                            const SemanticQueries& queries,
                                            const Target& target, int offset,
                                            const std::string& source) {
  const ExprAST& node = target.node();
  if (node.getType() == ASTNodeType::STRUCT_LITERAL) {
    return findLiteralField(
        program, queries, static_cast<const sun::ast::StructLiteralAST&>(node),
        offset, source);
  }
  if (auto own = ownDeclaration(node, offset, source)) {
    return own;
  }
  // Typed patterns contain a reference-shaped node for the binding name.
  // Resolve the declaration in the enclosing match before treating it as a use.
  for (auto it = target.chain.rbegin(); it != target.chain.rend(); ++it) {
    if ((*it)->getType() == ASTNodeType::MATCH) {
      if (auto own = ownDeclaration(**it, offset, source)) {
        return own;
      }
    }
  }
  return resolveSymbol(program, queries, target.chain, node);
}

/** Finds the declaration associated with a document byte offset. */
std::optional<Declaration> findDeclarationAt(const BlockExprAST& program,
                                             const SemanticQueries& queries,
                                             const std::string& documentPath,
                                             const std::string& source,
                                             int byteOffset) {
  // A type name written in an annotation stands for its definition. This is
  // checked on the tree as parsed: specialization clones carry no annotation
  // spans, so the redirected lookup below cannot see them.
  NodeFinder finder(documentPath, byteOffset);
  finder.visit(program);
  if (finder.chain().empty()) {
    return std::nullopt;
  }
  if (const sun::ast::TypeAnnotation* annotation =
          annotationIn(*finder.chain().back(), byteOffset)) {
    if (const ExprAST* decl = findAnnotatedType(program, *annotation)) {
      return declarationOf(*decl);
    }
  }

  std::optional<Target> target = locate(program, documentPath, byteOffset);
  if (!target) {
    return std::nullopt;
  }
  return declarationUnder(program, queries, *target, byteOffset, source);
}

}  // namespace sun::lsp
