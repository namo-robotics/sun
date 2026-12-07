/** Verifies that LLVM lowering owns layouts independently of semantic types. */
#include <gtest/gtest.h>

#include <barrier>
#include <future>
#include <memory>

#include "codegen/llvm_type_resolver.h"
#include "semantic_analysis/analysis_results.h"

/** Keeps semantic fixtures local to the type-lowering tests. */
namespace {
using sun::codegen::LLVMTypeResolver;
using sun::semantic_analysis::AnalysisResults;
using sun::semantic_analysis::DeclarationKind;
using sun::types::Types;

/** Builds nested storage once so several LLVM contexts can lower the same
 * types. */
struct SharedTypes {
  AnalysisResults analysis;
  std::shared_ptr<sun::types::EnumType> choice;
  std::shared_ptr<sun::types::ClassType> record;
  std::shared_ptr<sun::types::ArrayType> array;
  std::shared_ptr<sun::types::StaticPointerType> text;

  /** Completes all semantic fields before any lowering starts. */
  SharedTypes() {
    choice = analysis.types->getEnum(
        analysis.declarations.add(DeclarationKind::Enum, "Choice"));
    choice->addVariant("Empty", 0);
    choice->addVariant("Pointer", 1);
    choice->setVariantPayloadTypes(
        "Pointer",
        {std::make_shared<sun::types::RawPointerType>(Types::Int32())});
    record = analysis.types->getClass(
        analysis.declarations.add(DeclarationKind::Class, "Record"));
    text = std::make_shared<sun::types::StaticPointerType>(Types::UInt8());
    record->addField("choice", choice);
    record->addField("text", text);
    array = std::make_shared<sun::types::ArrayType>(record,
                                                    std::vector<size_t>{2, 3});
  }
};
}  // namespace

/** Shared semantic types must never return another context's LLVM objects. */
TEST(Tooling_Backend_TypeLowering, independent_contexts) {
  SharedTypes types;
  llvm::LLVMContext first;
  llvm::LLVMContext second;
  const llvm::DataLayout layout("e-p:64:64-i64:64");
  LLVMTypeResolver a(first, &layout);
  LLVMTypeResolver b(second, &layout);
  auto* firstArray = a.resolve(types.array);
  auto* secondArray = b.resolve(types.array);
  EXPECT_EQ(&firstArray->getContext(), &first);
  EXPECT_EQ(&secondArray->getContext(), &second);
  EXPECT_NE(firstArray, secondArray);
  EXPECT_EQ(firstArray, a.resolve(types.array));
  EXPECT_EQ(a.getClassStorageType(*types.record)->getElementType(0),
            a.getEnumStorageType(*types.choice));
  EXPECT_EQ(b.getClassStorageType(*types.record)->getElementType(1),
            b.resolve(types.text));
  EXPECT_EQ(&a.getEnumVariantStruct(*types.choice, "Pointer")->getContext(),
            &first);
  EXPECT_EQ(&b.getEnumVariantStruct(*types.choice, "Pointer")->getContext(),
            &second);
  EXPECT_EQ(layout.getTypeAllocSize(firstArray),
            layout.getTypeAllocSize(secondArray));
}

/** A target's enum sizing must not leak into a later lowering session. */
TEST(Tooling_Backend_TypeLowering, target_layout_isolation) {
  SharedTypes types;
  const llvm::DataLayout wide("e-p:64:64-i64:64");
  const llvm::DataLayout narrow("e-p:32:32-i64:32");
  {
    llvm::LLVMContext context;
    LLVMTypeResolver resolver(context, &wide);
    EXPECT_EQ(wide.getTypeAllocSize(resolver.resolve(types.choice)), 16u);
  }
  llvm::LLVMContext context;
  LLVMTypeResolver resolver(context, &narrow);
  EXPECT_EQ(narrow.getTypeAllocSize(resolver.resolve(types.choice)), 8u);
  EXPECT_EQ(
      resolver.getEnumVariantStruct(*types.choice, "Pointer")->getNumElements(),
      2u);
}

/** Read-only semantic descriptions can be lowered concurrently in separate
 * contexts. */
TEST(Tooling_Backend_TypeLowering, concurrent_contexts) {
  SharedTypes types;
  std::barrier start(2);
  /** Creates and destroys a worker's entire LLVM state locally. */
  auto lower = [&types, &start] {
    llvm::LLVMContext context;
    const llvm::DataLayout layout("e-p:64:64-i64:64");
    LLVMTypeResolver resolver(context, &layout);
    start.arrive_and_wait();
    auto* storage = resolver.resolve(types.array);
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
  AnalysisResults analysis;
  auto packed = analysis.types->getClass(
      analysis.declarations.add(DeclarationKind::Class, "Packed"));
  packed->setPacked(true);
  packed->addField("tag", Types::UInt8());
  packed->addField("value", Types::Int64());
  auto aligned = analysis.types->getClass(
      analysis.declarations.add(DeclarationKind::Class, "Aligned"));
  aligned->setAlignment(16);
  aligned->addField("value", Types::Int32());
  llvm::LLVMContext context;
  const llvm::DataLayout layout("e-p:64:64-i64:64");
  LLVMTypeResolver resolver(context, &layout);
  EXPECT_EQ(layout.getTypeAllocSize(resolver.resolve(packed)), 9u);
  EXPECT_EQ(layout.getABITypeAlign(resolver.resolve(aligned)).value(), 16u);
  EXPECT_TRUE(packed->isPacked());
  EXPECT_EQ(aligned->getFields().size(), 1u);
}

/** Representation-only pointer and closure types are shared within each
 * context. */
TEST(Tooling_Backend_TypeLowering, builtin_layouts_are_context_owned) {
  llvm::LLVMContext context;
  const llvm::DataLayout layout("e-p:64:64-i64:64");
  LLVMTypeResolver first(context, &layout);
  LLVMTypeResolver second(context, &layout);
  sun::types::LambdaType lambda(Types::Int32(), {Types::Int32()});
  EXPECT_EQ(first.resolve(lambda), second.resolve(lambda));
  auto array = std::make_shared<sun::types::ArrayType>(Types::Int32(),
                                                       std::vector<size_t>{});
  sun::types::ReferenceType reference(array, true);
  EXPECT_EQ(first.resolve(reference), second.resolve(reference));
  EXPECT_EQ(
      llvm::cast<llvm::StructType>(first.resolve(reference))->getNumElements(),
      3u);
  EXPECT_EQ(first.getStaticPtrType(), second.getStaticPtrType());
}
