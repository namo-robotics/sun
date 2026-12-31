#include "../../support/analysis_construction.h"
/** Verifies that LLVM lowering owns layouts independently of semantic types. */
#include <gtest/gtest.h>

#include <barrier>
#include <future>
#include <memory>
#include <string>

#include "codegen/llvm_type_resolver.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Support/Casting.h"
#include "parsing/lowering_pass.h"
#include "parsing/parser.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program_interface.h"
#include "semantic_analysis/semantic_analyzer.h"
#include "support/error.h"

/** Keeps published semantic fixtures local to the type-lowering tests. */
namespace {
using sun::codegen::LLVMTypeResolver;
using namespace sun::semantic_analysis::program;
using sun::semantic_analysis::ClassDeclarationRecord;

/** Analyze source and release all frontend state before lowering starts.
 * For example, class fields retain only program-owned type identities.
 * @param source Complete source declarations for the fixture.
 * @return Immutable semantic storage independent of its syntax and analyzer.
 */
std::unique_ptr<const SemanticUnit> analyzeTypes(const std::string& source) {
  auto parser = sun::parsing::Parser::createStringParser(source);
  auto syntax = parser.parseProgram();
  sun::parsing::LoweringPass().run(*syntax);
  sun::semantic_analysis::SemanticAnalyzer analyzer(
      std::make_shared<sun::semantic_analysis::ProgramInterface>());
  return sun::test::analyzeAndBuild(analyzer, *syntax, std::string(64, 'a'));
}

/** Find a fixture declaration by its unique name, reporting missing fixtures.
 */
DeclarationId named(const SemanticUnit& program, const std::string& name) {
  for (auto id : program.declarations().ids()) {
    if (program.declarations().getDefinedRecord(id).name == name) {
      return id;
    }
  }
  sun::support::logAndThrowError("Missing type-lowering fixture: " + name);
}

/** Builds nested storage once for lowering in independent LLVM contexts. */
struct SharedTypes {
  std::unique_ptr<const SemanticUnit> program;
  TypeId choice, record, array, text;
  DeclarationId pointerVariant;

  /** Complete every language type before any LLVM lowering starts. */
  SharedTypes()
      : program(analyzeTypes(R"(
    /** Holds either nothing or a raw address. */
    enum Choice { Empty, Pointer(raw_ptr<i32>) }
    /** Combines a payload enum and a static string view. */
    class Record { var choice: Choice; var text: static_ptr<u8>; }
    /** Publishes a multidimensional inline array type. */
    function accept(values: array<Record, 2, 3>) void {}
  )")) {
    choice = program->declarations()
                 .getDefinedRecord(named(*program, "Choice"))
                 .getType();
    record = program->declarations()
                 .getDefinedRecord(named(*program, "Record"))
                 .getType();
    array = program->declarations()
                .getDefinedRecord(named(*program, "values"))
                .getType();
    text = program->declarations()
               .getDefinedRecord(named(*program, "text"))
               .getType();
    pointerVariant = named(*program, "Pointer");
  }
};
}  // namespace

/** Shared semantic types must never return another context's LLVM objects. */
TEST(Tooling_Backend_TypeLowering, independent_contexts) {
  SharedTypes types;
  const auto& program = *types.program;
  llvm::LLVMContext first, second;
  const llvm::DataLayout layout("e-p:64:64-i64:64");
  LLVMTypeResolver a(first, &layout), b(second, &layout);
  auto* firstArray = a.resolve(program, types.array);
  auto* secondArray = b.resolve(program, types.array);
  EXPECT_EQ(&firstArray->getContext(), &first);
  EXPECT_EQ(&secondArray->getContext(), &second);
  EXPECT_NE(firstArray, secondArray);
  EXPECT_EQ(firstArray, a.resolve(program, types.array));
  EXPECT_EQ(llvm::cast<llvm::StructType>(a.resolve(program, types.record))
                ->getElementType(0),
            a.resolve(program, types.choice));
  EXPECT_EQ(llvm::cast<llvm::StructType>(b.resolve(program, types.record))
                ->getElementType(1),
            b.resolve(program, types.text));
  EXPECT_EQ(
      &a.getEnumVariantStruct(program, types.pointerVariant)->getContext(),
      &first);
  EXPECT_EQ(
      &b.getEnumVariantStruct(program, types.pointerVariant)->getContext(),
      &second);
  EXPECT_EQ(layout.getTypeAllocSize(firstArray),
            layout.getTypeAllocSize(secondArray));
}

/** A target's enum sizing must not leak into a later lowering session. */
TEST(Tooling_Backend_TypeLowering, target_layout_isolation) {
  SharedTypes types;
  const auto& program = *types.program;
  const llvm::DataLayout wide("e-p:64:64-i64:64"), narrow("e-p:32:32-i64:32");
  {
    llvm::LLVMContext context;
    LLVMTypeResolver resolver(context, &wide);
    EXPECT_EQ(wide.getTypeAllocSize(resolver.resolve(program, types.choice)),
              16u);
  }
  llvm::LLVMContext context;
  LLVMTypeResolver resolver(context, &narrow);
  EXPECT_EQ(narrow.getTypeAllocSize(resolver.resolve(program, types.choice)),
            8u);
  EXPECT_EQ(resolver.getEnumVariantStruct(program, types.pointerVariant)
                ->getNumElements(),
            2u);
}

/** Immutable language descriptions can be lowered in separate worker contexts.
 */
TEST(Tooling_Backend_TypeLowering, concurrent_contexts) {
  SharedTypes types;
  std::barrier start(2);
  /** Creates and destroys a worker's entire LLVM state locally. */
  auto lower = [&types, &start] {
    llvm::LLVMContext context;
    const llvm::DataLayout layout("e-p:64:64-i64:64");
    LLVMTypeResolver resolver(context, &layout);
    start.arrive_and_wait();
    auto* storage = resolver.resolve(*types.program, types.array);
    EXPECT_EQ(&storage->getContext(), &context);
    return layout.getTypeAllocSize(storage).getFixedValue();
  };
  auto first = std::async(std::launch::async, lower);
  auto second = std::async(std::launch::async, lower);
  EXPECT_EQ(first.get(), second.get());
}

/** Packing and explicit alignment remain properties of the lowered aggregate.
 */
TEST(Tooling_Backend_TypeLowering, class_storage_constraints) {
  auto program = analyzeTypes(R"(
    /** Stores fields without alignment padding. */
    packed_class Packed { var tag: u8; var value: i64; }
    /** Requires explicitly aligned class storage. */
    class Aligned { alignment: 16 var value: i32; }
  )");
  auto packed = named(*program, "Packed"), aligned = named(*program, "Aligned");
  llvm::LLVMContext context;
  const llvm::DataLayout layout("e-p:64:64-i64:64");
  LLVMTypeResolver resolver(context, &layout);
  EXPECT_EQ(layout.getTypeAllocSize(resolver.resolve(
                *program,
                program->declarations().getDefinedRecord(packed).getType())),
            9u);
  EXPECT_EQ(
      layout
          .getABITypeAlign(resolver.resolve(
              *program,
              program->declarations().getDefinedRecord(aligned).getType()))
          .value(),
      16u);
  EXPECT_TRUE(
      program->types()
          .getTypeRecord(
              program->declarations().getDefinedRecord(packed).getType())
          .packed);
  EXPECT_EQ(program->declarations()
                .getDefinedRecord<ClassDeclarationRecord>(aligned)
                .fields.size(),
            1u);
}

/** Pointer and closure representations are shared within one LLVM context. */
TEST(Tooling_Backend_TypeLowering, builtin_layouts_are_context_owned) {
  auto program = analyzeTypes(R"(
    /** Publishes closure and array-view parameter types. */
    function accept(callback: (i32) => i32, values: ref array<i32>) void {}
  )");
  const auto lambda = program->declarations()
                          .getDefinedRecord(named(*program, "callback"))
                          .getType();
  const auto reference = program->declarations()
                             .getDefinedRecord(named(*program, "values"))
                             .getType();
  llvm::LLVMContext context;
  const llvm::DataLayout layout("e-p:64:64-i64:64");
  LLVMTypeResolver first(context, &layout), second(context, &layout);
  EXPECT_EQ(first.resolve(*program, lambda), second.resolve(*program, lambda));
  EXPECT_EQ(first.resolve(*program, reference),
            second.resolve(*program, reference));
  EXPECT_EQ(llvm::cast<llvm::StructType>(first.resolve(*program, reference))
                ->getNumElements(),
            3u);
  EXPECT_EQ(first.getStaticPtrType(), second.getStaticPtrType());
}
