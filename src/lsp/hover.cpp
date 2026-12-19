// hover.cpp — Type information for the language server's hover request

#include "lsp/hover.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_common.h"
#include "ast/call_expr_ast.h"
#include "ast/class_definition_ast.h"
#include "ast/declare_type_ast.h"
#include "ast/enum_definition_ast.h"
#include "ast/expr_ast.h"
#include "ast/for_in_expr_ast.h"
#include "ast/function_ast.h"
#include "ast/generic_call_ast.h"
#include "ast/interface_definition_ast.h"
#include "ast/lambda_ast.h"
#include "ast/match_expr_ast.h"
#include "ast/module_ast.h"
#include "ast/prototype_ast.h"
#include "ast/reference_creation_ast.h"
#include "ast/struct_literal_ast.h"
#include "ast/type_annotation.h"
#include "ast/variable_creation_ast.h"
#include "ast/variable_reference_ast.h"
#include "codegen/intrinsics/intrinsics.h"
#include "intrinsics/declarations.h"
#include "lsp/declarations.h"
#include "lsp/name_ranges.h"
#include "lsp/semantic_queries.h"
#include "parsing/doc_comments.h"
#include "semantic_analysis/program/declarations/class_declaration_record.h"
#include "semantic_analysis/program/declarations/lifetime_kind.h"
#include "semantic_analysis/program/declarations/typed_declaration_record.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/visibility.h"
#include "support/source_location.h"

using sun::ast::ASTNodeType;
using sun::ast::ClassDefinitionAST;
using sun::ast::EnumDefinitionAST;
using sun::ast::ExprAST;
using sun::ast::InterfaceDefinitionAST;
using sun::support::SourceLocation;

/** Provides compiler-backed editor features through the language server
 * protocol. */
namespace sun::lsp {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

// ---------------------------------------------------------------------------
// Rendering types and signatures
// ---------------------------------------------------------------------------

/**
 * The annotation as the user wrote it, when the source span is available
 */
std::string annotationText(const sun::ast::TypeAnnotation& annotation,
                           const std::string& source) {
  std::string text = sliceSpan(source, annotation.span);
  return text.empty() ? annotation.toString() : text;
}

/** Formats generic parameters for editor hover text. */
std::string renderTypeParameters(
    const std::vector<sun::ast::TypeParameter>& params) {
  if (params.empty()) {
    return "";
  }
  std::string out = "<";
  for (size_t i = 0; i < params.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    out += params[i].toString();
  }
  return out + ">";
}

/**
 * `function name(a: i32, b: i32) i32` — resolved types when the analyzer
 * recorded them (specializations), otherwise the annotations as written
 */
std::string renderPrototype(const sun::ast::PrototypeAST& proto,
                            const std::string& keyword, const std::string& name,
                            bool isPublic, const std::string& source,
                            const SemanticBindings& bindings,
                            const SemanticQueries& queries,
                            const semantic::TypeRecord* signature) {
  if (proto.isGeneric()) {
    signature = nullptr;
  }
  // Constructors and destructors are spelled bare: no 'public', no
  // 'method', or return type. Throwing constructors still show 'throws'.
  bool isLifecycle = name == "init" || name == "deinit";
  std::string out;
  if (isPublic && !isLifecycle) {
    out += "public ";
  }
  if (proto.isConstMethod()) {
    out += "const ";
  }
  if (proto.isUnsafeMethod()) {
    out += "unsafe ";
  }
  if (!isLifecycle) {
    out += keyword;
    if (!name.empty()) {
      out += " " + name;
    }
  } else {
    out += name;
  }
  out += renderTypeParameters(proto.getTypeParameters());
  out += "(";

  const auto& args = proto.getArgs();
  const auto* resolved = signature ? &signature->parameters : nullptr;
  const size_t parameterOffset =
      resolved && resolved->size() == args.size() + 1 ? 1 : 0;
  if (resolved && resolved->size() != args.size() + parameterOffset) {
    resolved = nullptr;
  }
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) {
      out += ", ";
    }
    out += args[i].first + ": ";
    if (resolved && (*resolved)[i + parameterOffset]) {
      out += queries.renderType((*resolved)[i + parameterOffset], bindings);
    } else {
      out += annotationText(args[i].second, source);
    }
  }
  if (proto.hasVariadicParam()) {
    if (!args.empty()) {
      out += ", ";
    }
    out += proto.getVariadicParamName() + "...";
    if (proto.hasVariadicTypeAnnotation()) {
      out += ": " + annotationText(proto.getVariadicTypeAnnotation(), source);
    }
  }
  out += ")";

  const bool hasResult =
      signature && queries.type(signature->result)
          ? queries.type(signature->result)->kind != semantic::TypeKind::Void
          : proto.hasReturnType() && proto.getReturnType()->baseName != "void";
  if (isLifecycle && !hasResult) {
    if (proto.canThrow()) {
      out += " throws";
    }
    return out;
  }
  if (signature && queries.type(signature->result)) {
    out += " " + queries.renderType(signature->result, bindings);
  } else if (proto.hasReturnType()) {
    out += " " + annotationText(*proto.getReturnType(), source);
  }
  if (proto.canThrow()) {
    out += " throws";
  }
  return out;
}

/**
 * Hovers on definitions carry the comment stored on the node when the tree
 * has one (declarations loaded from a bundle); otherwise the caller looks it
 * up in the source.
 */
std::optional<Hover> hoverClass(const ClassDefinitionAST& cls, int offset,
                                const std::string& source,
                                const SemanticBindings& bindings,
                                const SemanticQueries& queries) {
  const auto* classRecord =
      dynamic_cast<const semantic::ClassDeclarationRecord*>(queries.declaration(
          queries.declarationAt(cls.getLocation(), cls.getName())));
  for (const auto& field : cls.getFields()) {
    SourceLocation span = field.location;
    if (field.type.span.endOffset) {
      span.endOffset = field.type.span.endOffset;
    }
    if (!spanContains(span, offset)) {
      continue;
    }
    std::string typeText;
    if (classRecord && !cls.isGeneric()) {
      for (auto id : classRecord->fields) {
        const auto* info = queries.declaration(id);
        if (info && info->name == field.name && queries.type(info->getType())) {
          typeText = queries.renderType(info->getType(), bindings);
          break;
        }
      }
    }
    if (typeText.empty()) {
      typeText = annotationText(field.type, source);
    }
    std::string prefix =
        field.visibility == sun::semantic_analysis::Visibility::Public
            ? "public var "
            : "var ";
    return Hover{prefix + field.name + ": " + typeText, field.doc, span};
  }

  std::string out = cls.isPublic() ? "public " : "";
  if (cls.isPartial()) {
    out += "partial ";
  }
  out += std::string(cls.classKeyword()) + " " + cls.getName() +
         renderTypeParameters(cls.getTypeParameters());
  if (cls.getExceptionParent()) {
    out += " extends " + annotationText(*cls.getExceptionParent(), source);
  }
  const auto& interfaces = cls.getImplementedInterfaces();
  for (size_t i = 0; i < interfaces.size(); ++i) {
    out += i == 0 ? " implements " : ", ";
    out += interfaces[i].name;
    for (size_t j = 0; j < interfaces[i].typeArguments.size(); ++j) {
      out += j == 0 ? "<" : ", ";
      out += annotationText(interfaces[i].typeArguments[j], source);
    }
    if (!interfaces[i].typeArguments.empty()) {
      out += ">";
    }
  }
  return Hover{out, cls.getDoc(), cls.getLocation()};
}

/** Builds hover details for an interface declaration or its members. */
std::optional<Hover> hoverInterface(const InterfaceDefinitionAST& iface,
                                    int offset, const std::string& source) {
  for (const auto& field : iface.getFields()) {
    SourceLocation span = field.location;
    if (field.type.span.endOffset) {
      span.endOffset = field.type.span.endOffset;
    }
    if (!spanContains(span, offset)) {
      continue;
    }
    return Hover{
        "var " + field.name + ": " + annotationText(field.type, source),
        field.doc, span};
  }
  std::string out = iface.isPublic() ? "public " : "";
  out += "interface " + iface.getName() +
         renderTypeParameters(iface.getTypeParameters());
  if (iface.getParent()) {
    out += " extends " + annotationText(*iface.getParent(), source);
  }
  return Hover{out, iface.getDoc(), iface.getLocation()};
}

/** Builds hover details for an enum declaration or its variants. */
std::optional<Hover> hoverEnum(const EnumDefinitionAST& enumDef, int offset,
                               const std::string& source) {
  for (const auto& variant : enumDef.getVariants()) {
    if (!spanContains(variant.location, offset)) {
      continue;
    }
    std::string out = enumDef.getName() + "." + variant.name;
    for (size_t i = 0; i < variant.payloadTypes.size(); ++i) {
      out += i == 0 ? "(" : ", ";
      out += annotationText(variant.payloadTypes[i], source);
    }
    if (variant.hasPayload()) {
      out += ")";
    }
    return Hover{out, variant.doc, variant.location};
  }
  std::string out = enumDef.isPublic() ? "public " : "";
  out += "enum " + enumDef.getName() +
         renderTypeParameters(enumDef.getTypeParameters());
  return Hover{out, enumDef.getDoc(), enumDef.getLocation()};
}

/** Bind written generic parameter names to the first analyzed source instance.
 */
SemanticBindings queryBindings(const Target& target,
                               const SemanticQueries& queries) {
  SemanticBindings result;
  for (const auto* node : target.chain) {
    const std::vector<sun::ast::TypeParameter>* parameters = nullptr;
    if (const auto* cls = dynamic_cast<const ClassDefinitionAST*>(node)) {
      parameters = &cls->getTypeParameters();
    } else if (const auto* function =
                   dynamic_cast<const sun::ast::FunctionAST*>(node)) {
      parameters = &function->getProto().getTypeParameters();
    }
    if (!parameters || parameters->empty() || node == &target.node()) {
      continue;
    }
    const auto* instance = queries.declaration(
        queries.declarationAt(node->getLocation(), declarationName(*node)));
    if (!instance || !instance->specialization) {
      continue;
    }
    const auto& arguments = instance->specialization->arguments;
    for (size_t i = 0; i < parameters->size() && i < arguments.size(); ++i) {
      result.emplace_back((*parameters)[i].name, arguments[i]);
    }
  }
  return result;
}

/** Read written type annotations when an abstract template has no concrete
 * instance. */
std::string writtenReferenceType(const Target& target, const std::string& name,
                                 const std::string& source) {
  if (auto local = findLocalDeclaration(target.chain, target.node(), name)) {
    if (const auto* variable =
            dynamic_cast<const sun::ast::VariableCreationAST*>(local->node)) {
      if (variable->hasTypeAnnotation()) {
        return annotationText(*variable->getTypeAnnotation(), source);
      }
    }
  }
  for (auto it = target.chain.rbegin(); it != target.chain.rend(); ++it) {
    const sun::ast::PrototypeAST* prototype = nullptr;
    if (const auto* function =
            dynamic_cast<const sun::ast::FunctionAST*>(*it)) {
      prototype = &function->getProto();
    } else if (const auto* lambda =
                   dynamic_cast<const sun::ast::LambdaAST*>(*it)) {
      prototype = &lambda->getProto();
    }
    if (!prototype) {
      continue;
    }
    for (const auto& parameter : prototype->getArgs()) {
      if (parameter.first == name) {
        return annotationText(parameter.second, source);
      }
    }
  }
  return "";
}

/** Render the named lifetime attached to a value's declared callable type. */
std::string renderSourceType(const SemanticQueries& queries,
                             semantic::TypeId type,
                             const SourceLocation& position,
                             const SemanticBindings& bindings) {
  std::string result = queries.renderType(type, bindings);
  const auto* value = queries.valueAt(position);
  const auto* selected =
      value ? dynamic_cast<const semantic::TypedDeclarationRecord*>(
                  queries.declaration(value->target))
            : nullptr;
  if (!selected || !result.starts_with("<'_>")) {
    return result;
  }
  const auto& lifetime = selected->lifetimes.lifetime;
  if (lifetime.kind == semantic::LifetimeKind::Receiver) {
    result.replace(0, 4, "<'this>");
  } else if (lifetime.kind == semantic::LifetimeKind::Parameter) {
    if (const auto* parameter = queries.declaration(lifetime.parameter)) {
      result.replace(0, 4, "<'" + parameter->name + ">");
    }
  }
  return result;
}

/** Builds hover details for the selected syntax node. */
std::optional<Hover> hoverNode(const Target& target, int offset,
                               const std::string& source,
                               const SemanticQueries& queries,
                               const SemanticBindings& bindings) {
  const ExprAST& node = target.node();
  const SourceLocation& range = node.getLocation();
  auto type = queries.typeAt(range, declarationName(node));

  // `prefix` followed by the node's own type, when it has one
  auto typed = [&](const std::string& prefix) -> std::optional<Hover> {
    if (!type) {
      if (const auto* reference =
              dynamic_cast<const sun::ast::VariableReferenceAST*>(&node)) {
        auto written =
            writtenReferenceType(target, reference->getName(), source);
        if (!written.empty()) {
          return Hover{prefix + written, "", range};
        }
      }
      return std::nullopt;
    }
    return Hover{prefix + renderSourceType(queries, type, range, bindings), "",
                 range};
  };

  switch (node.getType()) {
    case ASTNodeType::VARIABLE_REFERENCE:
      return typed(
          static_cast<const sun::ast::VariableReferenceAST&>(node).getName() +
          ": ");
    case ASTNodeType::THIS:
      return typed("this: ");
    case ASTNodeType::MEMBER_ACCESS:
      return typed(
          static_cast<const sun::ast::MemberAccessAST&>(node).getMemberName() +
          ": ");

    case ASTNodeType::VARIABLE_CREATION: {
      const auto& decl =
          static_cast<const sun::ast::VariableCreationAST&>(node);
      std::string prefix = std::string(decl.isConst() ? "const " : "var ") +
                           decl.getName() + ": ";
      if (type) {
        return Hover{prefix + queries.renderType(type, bindings), decl.getDoc(),
                     range};
      }
      if (decl.hasTypeAnnotation()) {
        return Hover{prefix + annotationText(*decl.getTypeAnnotation(), source),
                     decl.getDoc(), range};
      }
      return std::nullopt;
    }

    case ASTNodeType::REFERENCE_CREATION: {
      const auto& ref =
          static_cast<const sun::ast::ReferenceCreationAST&>(node);
      if (!type) {
        return std::nullopt;
      }
      auto referent = type;
      if (const auto* record = queries.type(type);
          record && record->kind == semantic::TypeKind::Reference) {
        referent = record->element;
      }
      if (!queries.type(referent)) {
        return std::nullopt;
      }
      std::string prefix = ref.isMutable() ? "ref " : "const ref ";
      return Hover{prefix + ref.getName() + ": " +
                       queries.renderType(referent, bindings),
                   "", range};
    }

    case ASTNodeType::FOR_IN_LOOP: {
      const auto& loop = static_cast<const sun::ast::ForInExprAST&>(node);
      std::string prefix = std::string(loop.isConst() ? "const " : "var ") +
                           loop.getLoopVar() + ": ";
      auto loopType = queries.typeAt(range, loop.getLoopVar());
      if (loopType) {
        return Hover{prefix + queries.renderType(loopType, bindings), "",
                     range};
      }
      return Hover{prefix + annotationText(loop.getLoopVarType(), source), "",
                   range};
    }

    case ASTNodeType::FUNCTION: {
      const auto& fn = static_cast<const sun::ast::FunctionAST&>(node);
      // A function declared inside a class or interface is a method, and is
      // spelled with the 'method' keyword
      bool isMethod = target.chain.size() > 1 &&
                      (target.chain[target.chain.size() - 2]->getType() ==
                           ASTNodeType::CLASS_DEFINITION ||
                       target.chain[target.chain.size() - 2]->getType() ==
                           ASTNodeType::INTERFACE_DEFINITION);
      return Hover{
          renderPrototype(
              fn.getProto(),
              isMethod      ? "method"
              : fn.isTest() ? "test_function"
                            : "function",
              fn.getProto().getName(), fn.isPublic(), source, bindings, queries,
              queries.type(queries.typeAt(range, fn.getProto().getName()))),
          fn.getProto().getDoc(), range};
    }
    case ASTNodeType::LAMBDA: {
      const auto& lambda = static_cast<const sun::ast::LambdaAST&>(node);
      return Hover{
          renderPrototype(lambda.getProto(), "lambda", "", false, source,
                          bindings, queries, queries.type(type)),
          "", range};
    }

    case ASTNodeType::CALL: {
      if (!type) {
        return std::nullopt;
      }
      const auto& call = static_cast<const sun::ast::CallExprAST&>(node);
      std::string callee = sliceSpan(source, call.getCallee()->getLocation());
      if (callee.empty()) {
        callee = call.getCallee()->toString();
      }
      return Hover{callee + "(...): " + queries.renderType(type, bindings), "",
                   range};
    }
    case ASTNodeType::GENERIC_CALL: {
      if (!type) {
        return std::nullopt;
      }
      const auto& call = static_cast<const sun::ast::GenericCallAST&>(node);
      std::string callee = call.getFunctionName();
      const auto* selected = queries.valueAt(range);
      const auto* declaration =
          selected ? queries.declaration(selected->target) : nullptr;
      if (declaration && declaration->specialization) {
        const auto& arguments = declaration->specialization->arguments;
        for (size_t i = 0; i < arguments.size(); ++i) {
          callee += i == 0 ? "<" : ", ";
          callee += queries.renderType(arguments[i], bindings);
        }
        if (!arguments.empty()) {
          callee += ">";
        }
      }
      return Hover{callee + "(...): " + queries.renderType(type, bindings), "",
                   range};
    }

    case ASTNodeType::CLASS_DEFINITION:
      return hoverClass(static_cast<const ClassDefinitionAST&>(node), offset,
                        source, bindings, queries);
    case ASTNodeType::INTERFACE_DEFINITION:
      return hoverInterface(static_cast<const InterfaceDefinitionAST&>(node),
                            offset, source);
    case ASTNodeType::ENUM_DEFINITION:
      return hoverEnum(static_cast<const EnumDefinitionAST&>(node), offset,
                       source);

    case ASTNodeType::STRUCT_LITERAL: {
      const auto& literal =
          static_cast<const sun::ast::StructLiteralAST&>(node);
      for (const auto& field : literal.getFields()) {
        if (!spanContains(field.location, offset)) {
          continue;
        }
        auto fieldType = field.value
                             ? queries.typeAt(field.value->getLocation())
                             : semantic::TypeId{};
        if (!fieldType) {
          return std::nullopt;
        }
        return Hover{
            field.name + ": " + queries.renderType(fieldType, bindings), "",
            field.location};
      }
      return typed("");
    }

    case ASTNodeType::MATCH: {
      const auto& match = static_cast<const sun::ast::MatchExprAST&>(node);
      for (const auto& arm : match.getArms()) {
        for (const auto& binding : arm.bindings) {
          auto bindingType = queries.typeAt(binding.location, binding.name);
          if (binding.isWildcard || !bindingType) {
            continue;
          }
          if (!spanContains(binding.location, offset)) {
            continue;
          }
          return Hover{
              binding.name + ": " + queries.renderType(bindingType, bindings),
              "", binding.location};
        }
      }
      return std::nullopt;
    }

    case ASTNodeType::DECLARE_TYPE: {
      const auto& decl = static_cast<const sun::ast::DeclareTypeAST&>(node);
      if (!type) {
        return std::nullopt;
      }
      std::string out = "declare ";
      if (decl.hasAlias()) {
        out += decl.getAliasName() + " = ";
      }
      out += queries.renderType(type, bindings);
      return Hover{out, "", range};
    }

    // Expressions: show the result type alone
    case ASTNodeType::NUMBER:
    case ASTNodeType::STRING_LITERAL:
    case ASTNodeType::CHAR_LITERAL:
    case ASTNodeType::BOOL_LITERAL:
    case ASTNodeType::NULL_LITERAL:
    case ASTNodeType::ARRAY_LITERAL:
    case ASTNodeType::BINARY:
    case ASTNodeType::UNARY:
    case ASTNodeType::TERNARY:
    case ASTNodeType::INDEX:
    case ASTNodeType::ARRAY_INDEX:
      return typed("");

    // Statements and everything else carry nothing worth showing
    default:
      return std::nullopt;
  }
}

/**
 * Hover for a type name written in an annotation: the definition's header
 * and its comment, with the annotation itself as the range
 */
std::optional<Hover> hoverAnnotation(const ExprAST& decl,
                                     const sun::ast::TypeAnnotation& annotation,
                                     const std::string& source,
                                     const SemanticQueries& queries) {
  std::optional<Hover> hover;
  switch (decl.getType()) {
    case ASTNodeType::CLASS_DEFINITION:
      hover = hoverClass(static_cast<const ClassDefinitionAST&>(decl), -1,
                         source, {}, queries);
      break;
    case ASTNodeType::INTERFACE_DEFINITION:
      hover = hoverInterface(static_cast<const InterfaceDefinitionAST&>(decl),
                             -1, source);
      break;
    case ASTNodeType::ENUM_DEFINITION:
      hover =
          hoverEnum(static_cast<const EnumDefinitionAST&>(decl), -1, source);
      break;
    case ASTNodeType::DECLARE_TYPE: {
      const auto& alias = static_cast<const sun::ast::DeclareTypeAST&>(decl);
      auto aliasType =
          queries.typeAt(alias.getLocation(), alias.getAliasName());
      if (!aliasType) {
        return std::nullopt;
      }
      std::string out = "declare ";
      if (alias.hasAlias()) {
        out += alias.getAliasName() + " = ";
      }
      out += queries.renderType(aliasType);
      hover = Hover{out, "", decl.getLocation()};
      break;
    }
    default:
      return std::nullopt;
  }
  if (hover) {
    hover->range = annotation.span;
  }
  return hover;
}

/** Shows compiler declarations only while the cursor is on an intrinsic name.
 */
std::optional<Hover> hoverIntrinsic(const Target& target, int byteOffset,
                                    const std::string& source) {
  using namespace sun::codegen::intrinsics;
  for (auto it = target.chain.rbegin(); it != target.chain.rend(); ++it) {
    const ExprAST* node = *it;
    std::string name;
    SourceLocation location = node->getLocation();
    if (node->getType() == ASTNodeType::GENERIC_CALL) {
      name =
          static_cast<const sun::ast::GenericCallAST&>(*node).getFunctionName();
    } else if (node->getType() == ASTNodeType::CALL) {
      const auto* callee =
          static_cast<const sun::ast::CallExprAST&>(*node).getCallee();
      if (!callee || callee->getType() != ASTNodeType::VARIABLE_REFERENCE) {
        continue;
      }
      name =
          static_cast<const sun::ast::VariableReferenceAST&>(*callee).getName();
      location = callee->getLocation();
    } else {
      continue;
    }
    const auto range = nameRange(location, name, source);
    if (!spanContains(range, byteOffset)) {
      continue;
    }
    std::string code;
    std::string documentation;
    for (const auto* proto : sun::intrinsics::intrinsicDeclarations()) {
      if (proto->getName() != name) {
        continue;
      }
      if (!code.empty()) {
        code += "\n";
      }
      code += renderPrototype(*proto, "function", name, false,
                              sun::intrinsics::intrinsicSource(), {},
                              SemanticQueries(nullptr, nullptr), nullptr);
      if (documentation.empty()) {
        documentation = proto->getDoc();
      }
    }
    if (code.empty()) {
      continue;
    }
    if (requiresUnsafeBlock(name)) {
      documentation += "\n\nRequires an unsafe block.";
    }
    return Hover{std::move(code), std::move(documentation), range};
  }
  return std::nullopt;
}

}  // namespace

/** Finds the most deeply nested syntax node covering a document offset. */
const ExprAST* findInnermostNodeAt(const sun::ast::BlockExprAST& program,
                                   const std::string& filePath,
                                   int byteOffset) {
  NodeFinder finder(normalizePath(filePath), byteOffset);
  finder.visit(program);
  return finder.chain().empty() ? nullptr : finder.chain().back();
}

/** Returns documentation and type details for the symbol under the cursor. */
std::optional<Hover> computeHover(const sun::ast::BlockExprAST& program,
                                  const SemanticQueries& queries,
                                  const std::string& filePath,
                                  const std::string& source, int byteOffset) {
  std::string documentPath = normalizePath(filePath);
  NodeFinder finder(documentPath, byteOffset);
  finder.visit(program);
  std::optional<Target> target;
  if (!finder.chain().empty()) {
    target = Target{finder.chain()};
  }
  if (!target) {
    return std::nullopt;
  }
  if (auto intrinsic = hoverIntrinsic(*target, byteOffset, source)) {
    return intrinsic;
  }

  // Synthesized modules share a declaration span but have distinct names.
  for (const auto* node : target->chain) {
    if (node->getType() != ASTNodeType::MODULE) {
      continue;
    }
    const auto& module = static_cast<const sun::ast::ModuleAST&>(*node);
    const auto& name = module.getNameLocation();
    if (name && spanContains(*name, byteOffset)) {
      return Hover{std::string(module.isPublic() ? "public " : "") + "module " +
                       module.getName(),
                   module.getDoc(), *name};
    }
  }

  // A type name written in an annotation stands for its definition
  std::optional<Declaration> declaration;
  std::optional<Hover> hover;
  if (const sun::ast::TypeAnnotation* annotation =
          annotationIn(target->node(), byteOffset)) {
    if (const ExprAST* decl = findAnnotatedType(program, *annotation)) {
      hover = hoverAnnotation(*decl, *annotation, source, queries);
      if (hover) {
        declaration = declarationOf(*decl);
      }
    }
  }
  if (!hover) {
    hover = hoverNode(*target, byteOffset, source, queries,
                      queryBindings(*target, queries));
  }
  if (!hover) {
    return hover;
  }

  // A definition documents itself (the range already points at a field or
  // variant when one was hit); anything else is documented by what it names
  if (!declaration) {
    ASTNodeType kind = target->node().getType();
    if (isDefinition(kind) || kind == ASTNodeType::ENUM_DEFINITION) {
      const SourceLocation& own = target->node().getLocation();
      // A field or variant on the definition's header line has no comment
      // line of its own; the one above belongs to the definition
      bool memberOnHeaderLine =
          hover->range.offset != own.offset && hover->range.line == own.line;
      if (!memberOnHeaderLine) {
        declaration = Declaration{hover->range, ""};
        if (!declaration->location.filePath) {
          declaration->location.filePath = own.filePath;
        }
      }
    } else {
      declaration =
          findDeclarationOf(program, queries, target->chain, target->node());
    }
  }

  // The comment stored on the declaration wins; otherwise read it from the
  // source the declaration was written in
  if (hover->documentation.empty() && declaration) {
    if (!declaration->doc.empty()) {
      hover->documentation = declaration->doc;
    } else {
      hover->documentation = sun::parsing::docCommentAbove(
          sourceFor(declaration->location, documentPath, source),
          declaration->location.line);
    }
  }
  return hover;
}

}  // namespace sun::lsp
