// ast_fwd.h — Forward declarations for all AST classes

#pragma once

/** Represents parsed Sun declarations, expressions, and statements. */
namespace sun::ast {

// Forward declarations for all AST node classes
struct TypeAnnotation;
class ExprAST;

// Literal nodes
class NumberExprAST;
class StringLiteralAST;
class CharLiteralAST;
class NullLiteralAST;
class BoolLiteralAST;
class ArrayLiteralAST;
class StructLiteralAST;

// Variable nodes
class VariableReferenceAST;
class VariableCreationAST;
class VariableAssignmentAST;
class ReferenceCreationAST;

// Expression nodes
class BinaryExprAST;
class UnaryExprAST;
class TernaryExprAST;
class ParenExprAST;
class InterpolatedStringAST;
class IndexAST;
class ArrayIndexAST;
class SliceExprAST;
class PackExpansionAST;

// Block and control flow nodes
class BlockExprAST;
class SourceFileAST;
class IfExprAST;
class MatchExprAST;
class ForExprAST;
class ForInExprAST;
class WhileExprAST;
class UnsafeBlockAST;
class ThrowAST;
class TryCatchAST;
class BreakAST;
class ContinueAST;
class ReturnExprAST;

// Function-related nodes
class PrototypeAST;
class FunctionAST;
class LambdaAST;
class CallExprAST;
class GenericCallAST;

// Class/interface/enum nodes
class ClassDefinitionAST;
class InterfaceDefinitionAST;
class EnumDefinitionAST;

// Member access nodes
class MemberAccessAST;
class MemberAssignmentAST;
class ThisExprAST;
class IndexedAssignmentAST;
class CompoundAssignmentAST;

// Moon import nodes
class MoonScopeAST;

// Error handling nodes

// Module/import nodes
class ModuleAST;
class UsingAST;
class QualifiedNameAST;

// Type declaration
class DeclareTypeAST;

}  // namespace sun::ast
