// debug_info_builder.cpp — DWARF debug metadata emission for -g builds

#include "codegen/debug_info_builder.h"

#include <llvm/ADT/SmallVector.h>
#include <llvm/BinaryFormat/Dwarf.h>
#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/DataLayout.h>
#include <llvm/IR/DebugInfo.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Metadata.h>
#include <llvm/IR/TrackingMDRef.h>
#include <llvm/IR/Type.h>
#include <llvm/Support/Casting.h>
#include <llvm/TargetParser/Triple.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "codegen/llvm_type_resolver.h"
#include "codegen/llvm_value_layouts.h"
#include "semantic_analysis/declarations/records/enum_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"
#include "support/source_location.h"
#include "support/source_path.h"

using sun::support::SourceLocation;

/** Translates analyzed Sun programs into LLVM instructions. */
namespace sun::codegen {

using namespace llvm;

DebugInfoBuilder::DebugInfoBuilder(llvm::Module* module, bool enabled,
                                   bool optimized, bool traceLocations)
    : module_(module), optimized_(optimized), fullDebug_(enabled) {
  if ((!enabled && !traceLocations) || !module) {
    return;
  }
  typeResolver_ = std::make_unique<LLVMTypeResolver>(module->getContext(),
                                                     &module->getDataLayout());
  di_ = std::make_unique<DIBuilder>(*module);
  if (!module->getModuleFlag("Debug Info Version")) {
    module->addModuleFlag(Module::Warning, "Debug Info Version",
                          DEBUG_METADATA_VERSION);
  }
  if (!module->getModuleFlag("Dwarf Version")) {
    // DWARF 5 except on Apple targets, whose toolchain (ld64's debug map,
    // dsymutil, older lldb) is happiest with 4 — the same default clang uses
    // there.
    bool darwin = llvm::Triple(module->getTargetTriple()).isOSDarwin();
    module->addModuleFlag(Module::Warning, "Dwarf Version", darwin ? 4 : 5);
  }
}

void DebugInfoBuilder::relativizeSourcePaths(
    Module& module, const std::string& entrypointDirectory) {
  module.setSourceFileName(sun::support::relativeSourcePath(
      module.getSourceFileName(), entrypointDirectory));
  DebugInfoFinder finder;
  finder.processModule(module);
  std::set<DIFile*> files;
  /** Collects files before mutation can merge identical metadata nodes. */
  auto collect = [&](DIScope* scope) {
    if (scope && scope->getFile()) {
      files.insert(scope->getFile());
    }
  };
  for (auto* unit : finder.compile_units()) {
    collect(unit);
  }
  for (auto* function : finder.subprograms()) {
    collect(function);
  }
  for (auto* scope : finder.scopes()) {
    collect(scope);
  }
  for (auto* type : finder.types()) {
    collect(type);
  }
  for (auto* global : finder.global_variables()) {
    if (auto* file = global->getVariable()->getFile()) {
      files.insert(file);
    }
  }
  std::vector<TrackingMDRef> tracked;
  for (auto* file : files) {
    tracked.emplace_back(file);
  }
  for (auto& reference : tracked) {
    auto* file = cast<DIFile>(reference.get());
    const auto path = (std::filesystem::path(file->getDirectory().str()) /
                       file->getFilename().str())
                          .lexically_normal();
    if (!path.is_absolute()) {
      continue;
    }
    const auto relative =
        sun::support::relativeSourcePath(path.string(), entrypointDirectory);
    file->replaceOperandWith(0, MDString::get(module.getContext(), relative));
    cast<DIFile>(reference.get())
        ->replaceOperandWith(1, MDString::get(module.getContext(), "."));
  }
  if (auto* sites = module.getNamedMetadata("sun.trace.throws")) {
    for (auto* site : sites->operands()) {
      const auto path = cast<MDString>(site->getOperand(0))->getString().str();
      site->replaceOperandWith(
          0,
          MDString::get(module.getContext(), sun::support::relativeSourcePath(
                                                 path, entrypointDirectory)));
    }
  }
}

DICompileUnit* DebugInfoBuilder::ensureCompileUnit(
    const std::optional<std::string>& hint) {
  if (cu_) {
    return cu_;
  }
  DIFile* file;
  if (hint && !hint->empty()) {
    file = getFile(hint);
  } else {
    file = di_->createFile(module_->getModuleIdentifier(), ".");
  }
  cu_ = di_->createCompileUnit(dwarf::DW_LANG_C_plus_plus_14, file, "sun",
                               /*isOptimized=*/optimized_, /*Flags=*/"",
                               /*RuntimeVersion=*/0);
  return cu_;
}

DIFile* DebugInfoBuilder::getFile(const std::optional<std::string>& path) {
  if (!di_) {
    return nullptr;
  }
  if (!path || path->empty()) {
    // Fall back to the compile unit's file for locations with no source path
    // (string-evaluated sources, synthesized nodes).
    return ensureCompileUnit(std::nullopt)->getFile();
  }
  auto it = fileCache_.find(*path);
  if (it != fileCache_.end()) {
    return it->second;
  }
  std::filesystem::path p(*path);
  DIFile* file = di_->createFile(
      p.filename().string(),
      p.has_parent_path() ? p.parent_path().string() : std::string("."));
  fileCache_[*path] = file;
  return file;
}

DISubprogram* DebugInfoBuilder::enterFunction(llvm::IRBuilderBase& builder,
                                              llvm::Function* func,
                                              const std::string& name,
                                              const SourceLocation& loc) {
  if (!di_ || !func) {
    return nullptr;
  }
  ensureCompileUnit(loc.filePath);
  DIFile* file = getFile(loc.filePath);
  auto* spType = di_->createSubroutineType(di_->getOrCreateTypeArray({}));
  // Persistent IDs are not C++ mangled names. Omitting that optional DWARF
  // attribute lets debuggers index the written name instead of the hash.
  const auto linkageName = func->getName().starts_with("_SUN2_")
                               ? llvm::StringRef{}
                               : func->getName();
  auto* sp =
      di_->createFunction(file, name, linkageName, file, loc.line, spType,
                          /*ScopeLine=*/loc.line, DINode::FlagPrototyped,
                          DISubprogram::SPFlagDefinition |
                              (optimized_ ? DISubprogram::SPFlagOptimized
                                          : DISubprogram::SPFlagZero));
  func->setSubprogram(sp);
  scopeStack_.push_back(sp);
  // Drop any location inherited from the enclosing function's codegen
  builder.SetCurrentDebugLocation(DebugLoc());
  return sp;
}

void DebugInfoBuilder::exitFunction(llvm::Function* func) {
  if (!di_ || !func) {
    return;
  }
  auto* sp = func->getSubprogram();
  if (!sp) {
    return;
  }
  while (!scopeStack_.empty()) {
    auto* top = scopeStack_.back();
    scopeStack_.pop_back();
    if (top == sp) {
      break;
    }
  }
  di_->finalizeSubprogram(sp);
}

bool DebugInfoBuilder::pushLexicalBlock(llvm::IRBuilderBase& builder,
                                        const SourceLocation& loc) {
  if (!di_ || scopeStack_.empty() || !builder.GetInsertBlock()) {
    return false;
  }
  auto* parent = dyn_cast<DILocalScope>(scopeStack_.back());
  auto* sp = builder.GetInsertBlock()->getParent()->getSubprogram();
  // Only nest under the subprogram currently being emitted; the stack top can
  // belong to another function around nested function codegen.
  if (!parent || !sp || parent->getSubprogram() != sp) {
    return false;
  }
  scopeStack_.push_back(di_->createLexicalBlock(parent, getFile(loc.filePath),
                                                loc.line, loc.column));
  return true;
}

void DebugInfoBuilder::popLexicalBlock() {
  if (!di_ || scopeStack_.empty()) {
    return;
  }
  if (isa<DILexicalBlock>(scopeStack_.back())) {
    scopeStack_.pop_back();
  }
}

void DebugInfoBuilder::attachExpressionLocation(llvm::IRBuilderBase& builder,
                                                const SourceLocation& loc) {
  if (!di_) {
    return;
  }
  auto* block = builder.GetInsertBlock();
  llvm::Function* func = block ? block->getParent() : nullptr;
  DISubprogram* sp = func ? func->getSubprogram() : nullptr;
  if (!sp) {
    // Functions without a subprogram must carry no locations — including any
    // stale one inherited from a previously emitted function.
    builder.SetCurrentDebugLocation(DebugLoc());
    return;
  }
  DIScope* scope = currentLocalScope(func);
  builder.SetCurrentDebugLocation(
      DILocation::get(module_->getContext(), loc.line, loc.column, scope));
}

void DebugInfoBuilder::clearLocation(llvm::IRBuilderBase& builder) {
  if (!di_) {
    return;
  }
  builder.SetCurrentDebugLocation(DebugLoc());
}

DILocalScope* DebugInfoBuilder::currentLocalScope(llvm::Function* func) const {
  auto* sp = func ? func->getSubprogram() : nullptr;
  if (!sp) {
    return nullptr;
  }
  for (auto it = scopeStack_.rbegin(); it != scopeStack_.rend(); ++it) {
    if (auto* local = dyn_cast<DILocalScope>(*it);
        local && local->getSubprogram() == sp) {
      return local;
    }
  }
  return sp;
}

void DebugInfoBuilder::declareVariable(llvm::IRBuilderBase& builder,
                                       llvm::AllocaInst* alloca,
                                       llvm::DILocalVariable* var,
                                       const SourceLocation& loc,
                                       llvm::DILocalScope* scope) {
  di_->insertDeclare(
      alloca, var, di_->createExpression(),
      DILocation::get(module_->getContext(), loc.line, loc.column, scope),
      builder.GetInsertBlock());
}

void DebugInfoBuilder::declareSemanticVariable(
    llvm::IRBuilderBase& builder, llvm::AllocaInst* alloca,
    const std::string& name,
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::TypeId type, const SourceLocation& loc,
    unsigned argument) {
  if (!fullDebug_ || !di_ || !alloca || !builder.GetInsertBlock()) {
    return;
  }
  auto* scope = currentLocalScope(builder.GetInsertBlock()->getParent());
  if (!scope) {
    return;
  }
  auto* metadata = resolveSemanticType(program, type);
  auto* variable =
      argument ? di_->createParameterVariable(scope, name, argument,
                                              getFile(loc.filePath), loc.line,
                                              metadata, true)
               : di_->createAutoVariable(scope, name, getFile(loc.filePath),
                                         loc.line, metadata, true);
  declareVariable(builder, alloca, variable, loc, scope);
}

DIType* DebugInfoBuilder::resolveSemanticType(
    const semantic_analysis::program::SemanticUnit& program,
    semantic_analysis::program::TypeId id) {
  if (auto found = programTypeCache_.find(id);
      found != programTypeCache_.end()) {
    return llvm::cast_or_null<llvm::DIType>(found->second.get());
  }
  const auto& type = program.types().getTypeRecord(id);
  using semantic_analysis::program::TypeKind;
  DIType* metadata = nullptr;
  switch (type.kind) {
    case TypeKind::Void:
      return nullptr;
    case TypeKind::Bool:
      metadata = di_->createBasicType("bool", 8, dwarf::DW_ATE_boolean);
      break;
    case TypeKind::Char:
      metadata = di_->createBasicType("char", 32, dwarf::DW_ATE_UTF);
      break;
    case TypeKind::Integer:
      metadata = di_->createBasicType(
          type.name, type.bitWidth,
          type.isSigned ? dwarf::DW_ATE_signed : dwarf::DW_ATE_unsigned);
      break;
    case TypeKind::Float:
      metadata =
          di_->createBasicType(type.name, type.bitWidth, dwarf::DW_ATE_float);
      break;
    case TypeKind::NullPointer:
      metadata = pointerTo(nullptr);
      break;
    case TypeKind::Pointer:
      metadata = pointerTo(resolveSemanticType(program, type.element));
      break;
    case TypeKind::StaticPointer: {
      auto* storage = typeResolver_->getStaticPtrType();
      metadata = structFor(
          "static_ptr", storage,
          {{"data", pointerTo(resolveSemanticType(program, type.element))},
           {"length", di_->createBasicType("i64", 64, dwarf::DW_ATE_signed)}});
      break;
    }
    case TypeKind::Nominal: {
      using namespace semantic_analysis::program;
      using sun::semantic_analysis::EnumDeclarationRecord;
      using sun::semantic_analysis::VariantDeclarationRecord;
      if (isClassValue(program, id)) {
        auto* storage =
            llvm::cast<llvm::StructType>(typeResolver_->resolve(program, id));
        auto* forward = di_->createReplaceableCompositeType(
            dwarf::DW_TAG_structure_type, type.name, cu_, cu_->getFile(), 0);
        programTypeCache_[id] = llvm::TrackingMDRef(forward);
        const auto& data = module_->getDataLayout();
        const auto* layout = data.getStructLayout(storage);
        llvm::SmallVector<llvm::Metadata*, 8> fields;
        unsigned index = 0;
        for (auto member : nominalMembers(program, type)) {
          const auto& field = program.declarations().getDefinedRecord(member);
          auto* fieldStorage = storage->getElementType(index);
          fields.push_back(di_->createMemberType(
              forward, field.name, cu_->getFile(), 0,
              data.getTypeSizeInBits(fieldStorage),
              data.getABITypeAlign(fieldStorage).value() * 8,
              layout->getElementOffsetInBits(index), DINode::FlagZero,
              resolveSemanticType(program, field.getType())));
          ++index;
        }
        metadata = di_->createStructType(
            cu_, type.name, cu_->getFile(), 0, data.getTypeSizeInBits(storage),
            data.getABITypeAlign(storage).value() * 8, DINode::FlagZero,
            nullptr, di_->getOrCreateArray(fields));
        di_->replaceTemporary(llvm::TempDIType(forward), metadata);
        if (!metadata->isResolved()) {
          metadata->resolveCycles();
        }
        break;
      }
      if (isInterfaceValue(program, id)) {
        metadata = structFor(
            type.name,
            LLVMValueLayouts::getOwnedInterfaceType(module_->getContext()),
            {{"owner", pointerTo(nullptr)},
             {"data", pointerTo(nullptr)},
             {"vtable", pointerTo(nullptr)},
             {"deinit", pointerTo(nullptr)}});
        break;
      }
      const auto& enumeration =
          program.declarations().getDefinedRecord<EnumDeclarationRecord>(
              type.declaration);
      const auto& integer =
          program.types().getTypeRecord(enumeration.underlyingType);
      llvm::SmallVector<llvm::Metadata*, 8> variants;
      for (auto member : nominalMembers(program, type)) {
        const auto& variant =
            program.declarations().getDefinedRecord<VariantDeclarationRecord>(
                member);
        variants.push_back(di_->createEnumerator(
            variant.name, *variant.variantTag, !integer.isSigned));
      }
      metadata = di_->createEnumerationType(
          cu_, type.name, cu_->getFile(), 0, integer.bitWidth, integer.bitWidth,
          di_->getOrCreateArray(variants),
          resolveSemanticType(program, enumeration.underlyingType));
      if (hasEnumPayload(program, id)) {
        auto* storage =
            llvm::cast<llvm::StructType>(typeResolver_->resolve(program, id));
        const auto& layout = module_->getDataLayout();
        auto* payload = storage->getElementType(1);
        auto* byte = di_->createBasicType("u8", 8, dwarf::DW_ATE_unsigned_char);
        auto* payloadMetadata = di_->createArrayType(
            layout.getTypeSizeInBits(payload),
            layout.getABITypeAlign(payload).value() * 8, byte,
            di_->getOrCreateArray({di_->getOrCreateSubrange(
                0, layout.getTypeAllocSize(payload))}));
        metadata = structFor(type.name, storage,
                             {{"tag", metadata}, {"payload", payloadMetadata}});
      }
      break;
    }
    case TypeKind::Lambda: {
      auto* pointer = pointerTo(nullptr);
      metadata = structFor("lambda", typeResolver_->getClosureType(),
                           {{"function", pointer}, {"environment", pointer}});
      break;
    }
    case TypeKind::Function: {
      llvm::SmallVector<llvm::Metadata*, 4> signature;
      signature.push_back(program.types().getTypeRecord(type.result).kind ==
                                  TypeKind::Void
                              ? nullptr
                              : resolveSemanticType(program, type.result));
      if (type.receiver) {
        signature.push_back(resolveSemanticType(program, type.receiver));
      }
      for (auto parameter : type.parameters) {
        signature.push_back(resolveSemanticType(program, parameter));
      }
      metadata = pointerTo(
          di_->createSubroutineType(di_->getOrCreateTypeArray(signature)));
      break;
    }
    case TypeKind::Reference: {
      const auto& referent = program.types().getTypeRecord(type.element);
      metadata =
          (referent.kind == TypeKind::Array && referent.dimensions.empty()) ||
                  semantic_analysis::program::isInterfaceValue(program,
                                                               type.element)
              ? resolveSemanticType(program, type.element)
              : pointerTo(resolveSemanticType(program, type.element));
      break;
    }
    case TypeKind::Array: {
      if (type.dimensions.empty()) {
        auto* integer = di_->createBasicType("u64", 64, dwarf::DW_ATE_unsigned);
        metadata = structFor(
            type.name,
            LLVMValueLayouts::getArrayViewType(module_->getContext()),
            {{"data", pointerTo(resolveSemanticType(program, type.element))},
             {"ndims", di_->createBasicType("i32", 32, dwarf::DW_ATE_signed)},
             {"dims", pointerTo(integer)}});
        break;
      }
      auto* layout = typeResolver_->resolve(program, id);
      const auto& data = module_->getDataLayout();
      llvm::SmallVector<llvm::Metadata*, 4> extents;
      for (auto extent : type.dimensions) {
        extents.push_back(di_->getOrCreateSubrange(0, extent));
      }
      metadata =
          di_->createArrayType(data.getTypeSizeInBits(layout),
                               data.getABITypeAlign(layout).value() * 8,
                               resolveSemanticType(program, type.element),
                               di_->getOrCreateArray(extents));
      break;
    }
    default:
      sun::support::logAndThrowError("Unsupported checked scalar debug type");
  }
  programTypeCache_[id] = llvm::TrackingMDRef(metadata);
  return metadata;
}

DIType* DebugInfoBuilder::pointerTo(DIType* pointee) {
  return di_->createPointerType(
      pointee, module_->getDataLayout().getPointerSizeInBits());
}

DIType* DebugInfoBuilder::structFor(
    const std::string& name, llvm::StructType* st,
    const std::vector<std::pair<std::string, DIType*>>& members) {
  const auto& dl = module_->getDataLayout();
  if (!st || !st->isSized() || members.size() > st->getNumElements()) {
    return di_->createUnspecifiedType(name);
  }
  const auto* layout = dl.getStructLayout(st);
  DIFile* file = ensureCompileUnit(std::nullopt)->getFile();
  SmallVector<Metadata*, 8> elems;
  // Forward-declare so member types may refer back to this struct.
  auto* fwd = di_->createReplaceableCompositeType(dwarf::DW_TAG_structure_type,
                                                  name, cu_, file, 0);
  for (size_t i = 0; i < members.size(); ++i) {
    llvm::Type* elemTy = st->getElementType(i);
    elems.push_back(di_->createMemberType(
        fwd, members[i].first, file, 0, dl.getTypeSizeInBits(elemTy),
        dl.getABITypeAlign(elemTy).value() * 8,
        layout->getElementOffsetInBits(i), DINode::FlagZero,
        members[i].second));
  }
  auto* full = di_->createStructType(
      cu_, name, file, 0, dl.getTypeSizeInBits(st),
      dl.getABITypeAlign(st).value() * 8, DINode::FlagZero,
      /*DerivedFrom=*/nullptr, di_->getOrCreateArray(elems));
  di_->replaceTemporary(llvm::TempDIType(fwd), full);
  // Per-function verification runs mid-codegen, before DIBuilder::finalize()
  // would resolve temporary-node cycles — resolve eagerly.
  if (!full->isResolved()) {
    full->resolveCycles();
  }
  return full;
}

void DebugInfoBuilder::finalize() {
  if (!di_ || finalized_) {
    return;
  }
  di_->finalize();
  finalized_ = true;
}

void DebugInfoBuilder::stripFromModule(llvm::Module& module) {
  llvm::StripDebugInfo(module);
  // StripDebugInfo leaves module flags; rebuild them without the debug ones.
  auto* flags = module.getModuleFlagsMetadata();
  if (!flags) {
    return;
  }
  SmallVector<Module::ModuleFlagEntry, 8> entries;
  module.getModuleFlagsMetadata(entries);
  flags->eraseFromParent();
  for (const auto& entry : entries) {
    StringRef key = entry.Key->getString();
    if (key == "Debug Info Version" || key == "Dwarf Version") {
      continue;
    }
    module.addModuleFlag(entry.Behavior, key, entry.Val);
  }
}

}  // namespace sun::codegen
