// ast_common.h — Common types shared by all AST nodes

#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/ast_fwd.h"
#include "ast/type_annotation.h"
#include "ast/type_constraint.h"

/** Defines Sun source syntax and persistent import metadata. */
namespace sun::ast {

/** Identifies the syntax-node shapes handled by compiler visitors. */
enum class ASTNodeType {
  THROW,
  TRY_CATCH,
  NUMBER,
  STRING_LITERAL,
  CHAR_LITERAL,  // 'a' (a char) or b'a' (a u8)
  NULL_LITERAL,
  BOOL_LITERAL,
  ARRAY_LITERAL,   // [1, 2, 3] or [[1, 2], [3, 4]]
  STRUCT_LITERAL,  // { color: "red", speed: 120 }
  ARRAY_INDEX,     // x[i] or x[i, j] for n-dimensional (legacy)
  INDEX,           // x[i] or x[i, j] or x[1:10, 3:5] for indexing/slicing
  SLICE,           // Slice expression: start:end or single index
  VARIABLE_REFERENCE,
  VARIABLE_CREATION,
  VARIABLE_ASSIGNMENT,
  REFERENCE_CREATION,  // ref x = y - creates a reference to y
  BINARY,
  UNARY,
  CALL,  // Unified call - callee is an expression (can be var ref, function
         // literal, etc.)
  PROTOTYPE,
  FUNCTION,
  LAMBDA,  // Anonymous function (lambda expression)
  IF,
  MATCH,  // match value { pattern => expr, ... }
  FOR_LOOP,
  FOR_IN_LOOP,  // for (var x: T in iterable) { ... }
  WHILE_LOOP,
  BLOCK,
  SOURCE_FILE,   // One source file's declarations and module fragments
  INDEXED_ASSIGNMENT,
  RETURN,
  IMPORT,        // import "file.sun";
  IMPORT_SCOPE,  // Expanded import scope (contains imported file's AST)
  MANIFEST,      // manifest { ... } - defines package metadata and entry point
  MODULE,        // module Name { ... }
  USING,         // using Module::name; or using Module::*;
  QUALIFIED_NAME,        // Namespace::name
  CLASS_DEFINITION,      // class Name { ... }
  INTERFACE_DEFINITION,  // interface Name { ... }
  ENUM_DEFINITION,       // enum Name { Variant1, Variant2, ... }
  MEMBER_ACCESS,         // object.field or object.method(...)
  THIS,                  // this keyword
  MEMBER_ASSIGNMENT,     // object.field = value
  BREAK_STMT,            // break statement
  CONTINUE_STMT,         // continue statement
  GENERIC_CALL,          // Generic function call: create<Type>(args...)
  PACK_EXPANSION,        // args... - expand a variadic parameter pack
  DECLARE_TYPE,          // declare [Alias =] Type<Args>;
  UNSAFE_BLOCK,          // unsafe { ... } - unsafe operations block
  MOON_SCOPE,            // Wrapper for moon import stubs with content hash
  COMPOUND_ASSIGNMENT,   // target op= value (+=, -=, ...)
  TERNARY,               // cond ? thenExpr : elseExpr
  INTERPOLATED_STRING,   // `text ${expr}` (parse tree only; lowered away)
  PAREN_EXPR             // (expr) grouping (parse tree only; lowered away)
};

/**
 * One generic type parameter, as written between the angle brackets: a name,
 * and optionally a constraint the type argument must satisfy.
 *
 *   &lt;T&gt;            name "T", no constraint — any type
 *   <T: _Numeric>  see TypeConstraint for the forms a constraint can take
 *
 * The constraint is checked when the generic is instantiated with a concrete
 * type argument, by the same predicate `_is<T>` uses in a function body.
 */
struct TypeParameter {
  std::string name;
  std::optional<TypeConstraint> constraint;

  /** Creates a named generic parameter with its optional type constraint. */
  TypeParameter() = default;

  /** Creates a named generic parameter with its optional type constraint. */
  explicit TypeParameter(std::string n,
                         std::optional<TypeConstraint> c = std::nullopt)
      : name(std::move(n)), constraint(std::move(c)) {}

  /** Compares the stored values for equality. */
  bool operator==(const TypeParameter& other) const {
    return name == other.name && constraint == other.constraint;
  }

  /**
   * `T`, or `T: _Numeric` — how the parameter reads in source.
   */
  std::string toString() const {
    return constraint ? name + ": " + constraint->toString() : name;
  }
};

/**
 * One lifetime parameter, as written between the angle brackets with a
 * leading apostrophe, before any type parameters:
 *
 *   <'a>        function pick<'a>(...)
 *   <'a, T>     class Pair<'a, T> { ... }
 *
 * A lifetime names the stack frame a `<'a>` lambda's environment or a
 * `ref 'a T` referent lives in, so two positions in one signature can be
 * declared to share it. Lifetimes are erased before codegen: they never
 * distinguish types, emitted symbols, or generic specializations.
 */
struct LifetimeParameter {
  std::string name;
  sun::support::SourceLocation span;

  /** Creates a named lifetime parameter retaining its source position. */
  LifetimeParameter() = default;

  /** Creates a named lifetime parameter retaining its source position. */
  explicit LifetimeParameter(std::string n, sun::support::SourceLocation s = {})
      : name(std::move(n)), span(std::move(s)) {}

  /** Compares the stored values for equality. */
  bool operator==(const LifetimeParameter& other) const {
    return name == other.name;
  }

  /**
   * `'a` — how the parameter reads in source.
   */
  std::string toString() const { return "'" + name; }
};

/** The names of the lifetime parameters, in declaration order. */
inline std::vector<std::string> lifetimeParameterNames(
    const std::vector<LifetimeParameter>& params) {
  std::vector<std::string> names;
  names.reserve(params.size());
  for (const auto& param : params) {
    names.push_back(param.name);
  }
  return names;
}

/**
 * The names alone, for the many places that only care what a parameter is
 * called (substitution, scope registration).
 */
inline std::vector<std::string> typeParameterNames(
    const std::vector<TypeParameter>& params) {
  std::vector<std::string> names;
  names.reserve(params.size());
  for (const auto& p : params) {
    names.push_back(p.name);
  }
  return names;
}

/**
 * The trailing value pack in a parameter list, as written at the end of the
 * parentheses: a name, and the type annotation after its colon.
 *
 *   args...                  name "args", anything the call supplies
 *   args...: _params_of&lt;T&gt;   the parameters T's `init` takes, or, when T
 * is a lambda, the parameters that lambda takes
 *
 * The annotation sits where an ordinary parameter's type sits, but it stands
 * for a whole parameter list rather than one type, and the call's arguments
 * are checked against it. It is not a constraint in the `<T: _Numeric>` sense:
 * it does not narrow which types are allowed, it says where the pack's
 * parameters come from.
 *
 * A pack is not a type. It stands for however many arguments the call passes,
 * so a declaration holding one is a template: it is monomorphized once per
 * argument tuple, and the pack's elements become ordinary positional
 * parameters labeled `_args_0`, `_args_1`, … in that specialization.
 * These labels are not bindings visible to source code.
 */
struct VariadicParam {
  std::string name;
  std::optional<TypeAnnotation> typeAnnotation;

  /** Creates a variadic parameter with its optional element annotation. */
  VariadicParam() = default;

  /** Creates a variadic parameter with its optional element annotation. */
  explicit VariadicParam(std::string n,
                         std::optional<TypeAnnotation> annot = std::nullopt)
      : name(std::move(n)), typeAnnotation(std::move(annot)) {}

  /** Reports whether this object has type annotation. */
  bool hasTypeAnnotation() const { return typeAnnotation.has_value(); }

  /** Return an internal element label, such as `_args_0`.
   * Expansion refers to elements by declaration local ID, not by this label.
   * @param i Position in the specialized pack.
   * @return Label used in declaration records and diagnostics.
   */
  std::string getElementLabel(size_t i) const {
    return "_" + name + "_" + std::to_string(i);
  }
};

}  // namespace sun::ast
