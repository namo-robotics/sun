#pragma once

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {
class CodegenVisitor;
}

/** Provides the scope manager responsible for variable storage and cleanup. */
namespace sun::codegen::scopes {
class ScopeManager;
}

#include "codegen/codegen_state.h"

/** Generates enum representations and operations on enum values. */
namespace sun::codegen::enums {

/** Emits enum definitions, variants, matches, and payload cleanup. */
class EnumGenerator {
 public:
  /** Uses the shared state and services of the enclosing code generator. */
  EnumGenerator(sun::codegen::CodegenState& state,
                sun::codegen::CodegenVisitor& gen)
      : state_(state),
        gen_(gen),
        ctx(state.ctx),
        typeResolver(state.typeResolver) {}

  /** Disallows copying so the owned state cannot be duplicated. */
  EnumGenerator(const EnumGenerator&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  EnumGenerator& operator=(const EnumGenerator&) = delete;

  /** Construct a checked payload enum using its selected variant and converted
   * values. */
  llvm::Value* codegenVariantConstruction(
      const semantic_analysis::program::ConstructNode& node);

 private:
  /** Provides the scope manager responsible for variable storage and cleanup.
   */
  sun::codegen::scopes::ScopeManager& scopes();

  sun::codegen::CodegenState& state_;
  sun::codegen::CodegenVisitor& gen_;
  sun::codegen::CodegenContext& ctx;
  sun::codegen::LLVMTypeResolver& typeResolver;
};

}  // namespace sun::codegen::enums
