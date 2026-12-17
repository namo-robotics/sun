/** @file Resolved inputs supplied to semantic builder operations. */
#pragma once
#include "semantic_analysis/program/semantic_program.h"

/** Owns resolved compiler data independently of syntax and LLVM. */
namespace sun::semantic_analysis::program {

/** Resolved metadata used when assembling a call operation. */
struct CallOptions {
  SemanticNodeId callable = {};
  bool usesIndexProtocol = false;
  std::vector<DeclarationId> initializedFields = {};
};

/** Resolved metadata used when assembling a closure operation. */
struct ClosureOptions {
  DeclarationId environment = {};
  bool boundMethod = false;
};

/** Resolved metadata used when assembling an intrinsic operation. */
struct IntrinsicOptions {
  DeclarationId exceptionBinding = {};
  TypeId typeArgument = {};
  DeclarationId successVariant = {};
  DeclarationId failureVariant = {};
};

/** Resolved compiler operation and the declarations selected by analysis.
 * For example, enum decoding supplies its success and failure variants.
 */
struct ResolvedIntrinsic {
  TypeId type;
  ValueCategory category;
  SourceOrigin origin;
  sun::intrinsics::Intrinsic operation;
  std::vector<SemanticNodeId> operands;
  DeclarationId exceptionBinding;
  TypeId typeArgument;
  DeclarationId successVariant;
  DeclarationId failureVariant;
};

/** A capture selected by analysis, with the storage it captures.
 * For example, an owned capture moves a load of that storage into the closure.
 */
struct ResolvedCapture {
  DeclarationId declaration;
  TypeId type;
  SemanticNodeId storage;
  CaptureMode mode;
  bool isConst;
};

/** Operations retained between beginning a lambda and completing its body.
 * For example, a captured local needs environment initialization before the
 * closure value is evaluated. This object holds IDs, never source syntax.
 */
struct LambdaConstruction {
  DeclarationId declaration;
  std::vector<Capture> captures;
  DeclarationId environment;
  SemanticNodeId initialization;
};

}  // namespace sun::semantic_analysis::program
