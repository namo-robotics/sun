/** Packs source locations into relocatable program data before code is
 * published. */
#include "driver/exception_sources.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/DebugInfo/DIContext.h"
#include "llvm/DebugInfo/DWARF/DWARFContext.h"
#include "llvm/ExecutionEngine/JITLink/JITLink.h"
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/ObjectLinkingLayer.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Metadata.h"
#include "llvm/ObjCopy/ConfigManager.h"
#include "llvm/ObjCopy/ObjCopy.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/ELFTypes.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Object/SymbolSize.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/CodeGen.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/MemoryBufferRef.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "runtime/exception_sources.h"

/** Builds indexes using compiler memory, outside allocation-free execution. */
namespace sun::driver {
/** Keeps serialized layout and LLVM object handling local to index
 * construction. */
namespace {
constexpr llvm::StringLiteral mapName = "__sun_exception_source_map";
constexpr llvm::StringLiteral elfMapSection = ".sun_exception_sources";
constexpr llvm::StringLiteral machoMapSection = "__DATA,__sun_except";

/** Indexes physical functions, including adapters that may contain inlined
 * source calls. */
std::vector<llvm::Function*> sourceFunctions(llvm::Module& module) {
  std::vector<llvm::Function*> functions;
  for (auto& function : module) {
    const auto* debug = function.getSubprogram();
    if (function.isDeclarationForLinker() || !debug) {
      continue;
    }
    functions.push_back(&function);
  }
  return functions;
}

/** Packs an index into growable compiler memory before publishing its bytes. */
class IndexWriter {
 public:
  std::vector<char> bytes;
  std::size_t used;
  bool failed = false;
  std::map<std::string, std::uint32_t> strings;
  /** Identifies an inline chain by every field used in source reporting. */
  using FrameChain = std::vector<std::array<std::uint32_t, 5>>;
  std::map<FrameChain, std::uint32_t> frameChains;

  /** Copies the header and relocated function records, preserving their
   * offsets.
   * @param data Original header and function records from the emitted object.
   * @param prefixSize Number of bytes whose relocations must remain unchanged.
   */
  IndexWriter(const char* data, std::size_t prefixSize)
      : bytes(data, data + prefixSize), used(prefixSize) {}

  /** Appends aligned space, rejecting sizes that cannot fit the runtime format.
   * @param count Number of bytes to append.
   * @return Relative offset, or zero when the format limit is exceeded. */
  std::uint32_t reserve(std::size_t count) {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    if (used > maximum - 7) {
      failed = true;
      return 0;
    }
    const auto offset = (used + 7) & ~std::size_t(7);
    if (count > maximum - offset) {
      failed = true;
      return 0;
    }
    used = offset + count;
    bytes.resize(used);
    return static_cast<std::uint32_t>(offset);
  }

  /** Stores an identical inline chain once for all rows in this index.
   * For example, disjoint instruction ranges at the same source location can
   * refer to the same immutable frames without changing their address ranges.
   * @param frames Ordered source frames, including their throw labels.
   * @return Relative offset of the frames, or zero on a format-limit error. */
  std::uint32_t frameChain(
      const std::vector<runtime::ExceptionSourceFrame>& frames) {
    FrameChain key;
    for (const auto& frame : frames) {
      key.push_back(
          {frame.name, frame.file, frame.line, frame.column, frame.throwLabel});
    }
    if (auto found = frameChains.find(key); found != frameChains.end()) {
      return found->second;
    }
    const auto offset =
        reserve(frames.size() * sizeof(runtime::ExceptionSourceFrame));
    if (!offset) {
      return 0;
    }
    if (!frames.empty()) {
      std::memcpy(bytes.data() + offset, frames.data(),
                  frames.size() * sizeof(frames.front()));
    }
    frameChains.emplace(std::move(key), offset);
    return offset;
  }

  /** Stores a string once and returns its relative offset. */
  std::uint32_t string(const std::string& value) {
    if (auto found = strings.find(value); found != strings.end()) {
      return found->second;
    }
    const auto offset = reserve(value.size() + 1);
    if (!offset) {
      return 0;
    }
    std::memcpy(bytes.data() + offset, value.c_str(), value.size() + 1);
    strings.emplace(value, offset);
    return offset;
  }
};

/** Trims a dedicated Mach-O section before LLVM rewrites the object layout.
 * LLVM's section-update operation cannot resize sections in unnamed object
 * segments. Updating this isolated section's extent preserves every relocation
 * in its function-record prefix; the object writer removes the trailing hole.
 * @param file Mutable compiler-produced Mach-O object.
 * @param bytes Packed index no larger than the original scratch reservation.
 * @return Success, or an error if the dedicated section cannot hold the index.
 */
llvm::Error trimMachOSourceSection(llvm::object::MachOObjectFile& file,
                                   llvm::StringRef bytes) {
  for (const auto& command : file.load_commands()) {
    if (command.C.cmd != llvm::MachO::LC_SEGMENT_64) {
      continue;
    }
    const auto segment = file.getSegment64LoadCommand(command);
    const auto* cursor = command.Ptr + sizeof(llvm::MachO::segment_command_64);
    for (unsigned index = 0; index < segment.nsects; ++index) {
      llvm::MachO::section_64 section;
      std::memcpy(&section, cursor, sizeof(section));
      if (llvm::StringRef(section.sectname, sizeof(section.sectname))
              .rtrim('\0') == "__sun_except") {
        if (bytes.size() > section.size ||
            section.offset > file.getData().size() ||
            bytes.size() > file.getData().size() - section.offset) {
          return llvm::createStringError(
              "Exception source index exceeded Mach-O scratch storage");
        }
        std::memcpy(const_cast<char*>(file.getData().data()) + section.offset,
                    bytes.data(), bytes.size());
        llvm::support::endian::write64le(
            const_cast<char*>(cursor) + offsetof(llvm::MachO::section_64, size),
            bytes.size());
        return llvm::Error::success();
      }
      cursor += sizeof(section);
    }
  }
  return llvm::createStringError("Missing Mach-O exception source section");
}

/** Resize the ELF source section without replacing its relocation target.
 * For example, append packed index data and update the existing section header;
 * the object writer then compacts the layout while retaining section identity.
 * @param file Object backed by the caller's mutable buffer.
 * @param name Dedicated source-index section name.
 * @param bytes Packed index, which may exceed the original relocation prefix.
 * @return An owned ELF input with the updated section, or an object error.
 */
llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> resizeELFSourceSection(
    llvm::object::ELF64LEObjectFile& file, llvm::StringRef name,
    llvm::StringRef bytes) {
  for (const auto& section : file.sections()) {
    auto sectionName = section.getName();
    if (!sectionName) {
      return sectionName.takeError();
    }
    if (*sectionName != name) {
      continue;
    }
    const auto alignment = section.getAlignment().value();
    const auto offset =
        (file.getData().size() + alignment - 1) & ~(alignment - 1);
    auto resized =
        llvm::WritableMemoryBuffer::getNewMemBuffer(offset + bytes.size());
    std::memcpy(resized->getBufferStart(), file.getData().data(),
                file.getData().size());
    std::memcpy(resized->getBufferStart() + offset, bytes.data(), bytes.size());
    const auto* original = file.getSection(section.getRawDataRefImpl());
    const auto headerOffset =
        reinterpret_cast<const char*>(original) - file.getData().data();
    auto* header = reinterpret_cast<llvm::object::ELF64LE::Shdr*>(
        resized->getBufferStart() + headerOffset);
    header->sh_offset = offset;
    header->sh_size = bytes.size();
    return std::unique_ptr<llvm::MemoryBuffer>(std::move(resized));
  }
  return llvm::createStringError("Missing ELF exception source section");
}

/** Replaces a native index section with its exact packed contents.
 * For example, an index with only a few source rows has no instruction-based
 * padding. LLVM rewrites section offsets and preserves relocations.
 * @param file Object backed by the caller's mutable buffer.
 * @param section Dedicated source-index section name for the object format.
 * @param bytes Packed header, function records, strings, frames, and rows.
 * @return A complete rewritten object, or an object-format error. */
llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> writeSourceSection(
    llvm::object::ObjectFile& file, llvm::StringRef section,
    llvm::StringRef bytes) {
  if (auto* elf = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(&file)) {
    for (const auto& symbol : elf->symbols()) {
      auto name = symbol.getName();
      if (!name) {
        return name.takeError();
      }
      if (*name != mapName) {
        continue;
      }
      auto entry = elf->getSymbol(symbol.getRawDataRefImpl());
      if (!entry) {
        return entry.takeError();
      }
      // The object views our writable buffer. Update the symbol extent before
      // objcopy reads it; all function-pointer relocations stay in the prefix.
      const_cast<llvm::object::ELF64LE::Sym*>(*entry)->st_size = bytes.size();
    }
  }
  llvm::objcopy::ConfigManager config;
  std::unique_ptr<llvm::MemoryBuffer> resizedBuffer;
  std::unique_ptr<llvm::object::ObjectFile> resizedObject;
  if (auto* elf = llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(&file)) {
    auto resized = resizeELFSourceSection(*elf, section, bytes);
    if (!resized) {
      return resized.takeError();
    }
    resizedBuffer = std::move(*resized);
    auto parsed = llvm::object::ObjectFile::createObjectFile(
        resizedBuffer->getMemBufferRef());
    if (!parsed) {
      return parsed.takeError();
    }
    resizedObject = std::move(*parsed);
  } else if (auto* macho =
                 llvm::dyn_cast<llvm::object::MachOObjectFile>(&file)) {
    if (auto error = trimMachOSourceSection(*macho, bytes)) {
      return std::move(error);
    }
  } else {
    config.Common.UpdateSection.emplace_back(
        section, llvm::MemoryBuffer::getMemBufferCopy(bytes));
  }
  std::string rewritten;
  llvm::raw_string_ostream output(rewritten);
  if (auto error = llvm::objcopy::executeObjcopyOnBinary(
          config, resizedObject ? *resizedObject : file, output)) {
    return std::move(error);
  }
  return llvm::MemoryBuffer::getMemBufferCopy(rewritten);
}

/** Normalizes recorded source paths without resolving relative library paths;
 * rejects synthetic filenames. */
std::string sourcePath(llvm::StringRef path) {
  const std::filesystem::path source(path.str());
  if (path.empty() || source.filename().string().starts_with("<")) {
    return {};
  }
  return source.lexically_normal().generic_string();
}

/** Maps each source throw location to its readable label before indexing rows.
 */
std::map<std::pair<std::string, std::uint64_t>, std::string> throwLabels(
    const llvm::Module& module) {
  std::map<std::pair<std::string, std::uint64_t>, std::string> labels;
  if (const auto* sites = module.getNamedMetadata("sun.trace.throws")) {
    for (const auto* site : sites->operands()) {
      const auto path = sourcePath(
          llvm::cast<llvm::MDString>(site->getOperand(0))->getString());
      const auto line =
          llvm::mdconst::extract<llvm::ConstantInt>(site->getOperand(1))
              ->getZExtValue();
      labels.try_emplace(
          std::make_pair(path, line),
          llvm::cast<llvm::MDString>(site->getOperand(2))->getString().str());
    }
  }
  return labels;
}

}  // namespace

void prepareExceptionSources(llvm::Module& module, bool jit) {
  if (module.getNamedGlobal(mapName)) {
    return;
  }
  const auto functions = sourceFunctions(module);
  if (functions.empty()) {
    return;
  }
  // Capture occurs at calls, so synchronous tables also cover non-throwing
  // functions. Asynchronous tables can break cleanup resumption on Darwin at
  // O0.
  for (auto& function : module) {
    if (!function.isDeclaration()) {
      function.setUWTableKind(llvm::UWTableKind::Sync);
    }
  }
  auto& context = module.getContext();
  auto* ptr = llvm::PointerType::getUnqual(context);
  auto* i32 = llvm::Type::getInt32Ty(context);
  auto* i64 = llvm::Type::getInt64Ty(context);
  auto* record = llvm::StructType::get(ptr, i64, i32, i32);
  std::vector<llvm::Constant*> records;
  std::size_t instructionCount = 0;
  for (auto* function : functions) {
    instructionCount += function->getInstructionCount();
    records.push_back(llvm::ConstantStruct::get(
        record,
        {function, llvm::ConstantInt::get(i64, 0),
         llvm::ConstantInt::get(i32, 0), llvm::ConstantInt::get(i32, 0)}));
  }
  const llvm::Triple target(module.getTargetTriple());
  const bool compact =
      !jit && (target.isOSBinFormatELF() || target.isOSDarwin());
  // ELF can grow the relocatable prefix after DWARF indexing. Mach-O needs
  // scratch storage during emission, which is trimmed before linking. JIT
  // and other formats retain their existing reserved layout.
  const auto payloadSize =
      compact && target.isOSBinFormatELF()
          ? 0
          : 4096 + instructionCount * 256 + functions.size() * 1024;
  auto* array = llvm::ArrayType::get(record, records.size());
  auto* payload =
      llvm::ArrayType::get(llvm::Type::getInt8Ty(context), payloadSize);
  auto* type = llvm::StructType::get(ptr, i32, i32, array, payload);
  const auto total = sizeof(runtime::ExceptionSourceMap) +
                     records.size() * sizeof(runtime::ExceptionSourceFunction) +
                     payloadSize;
  auto* map = new llvm::GlobalVariable(
      module, type, false, llvm::GlobalValue::InternalLinkage,
      llvm::ConstantStruct::get(type,
                                {llvm::ConstantPointerNull::get(ptr),
                                 llvm::ConstantInt::get(i32, records.size()),
                                 llvm::ConstantInt::get(i32, total),
                                 llvm::ConstantArray::get(array, records),
                                 llvm::ConstantAggregateZero::get(payload)}),
      mapName);
  if (compact) {
    map->setSection(target.isOSBinFormatELF() ? elfMapSection
                                              : machoMapSection);
  }
  map->setAlignment(llvm::Align(8));
  llvm::appendToCompilerUsed(module, {map});
  if (!jit) {
    auto* init = llvm::Function::Create(
        llvm::FunctionType::get(llvm::Type::getVoidTy(context), false),
        llvm::GlobalValue::InternalLinkage, "__sun_register_exception_sources",
        module);
    llvm::IRBuilder<> builder(llvm::BasicBlock::Create(context, "entry", init));
    builder.CreateCall(module.getOrInsertFunction("sun_eh_register_source_map",
                                                  builder.getVoidTy(), ptr),
                       {map});
    builder.CreateRetVoid();
    llvm::appendToGlobalCtors(module, init, 0);
  }
}

llvm::Expected<std::unique_ptr<llvm::MemoryBuffer>> indexExceptionSources(
    llvm::Module& module, llvm::MemoryBufferRef input) {
  auto output =
      llvm::WritableMemoryBuffer::getNewUninitMemBuffer(input.getBufferSize());
  std::memcpy(output->getBufferStart(), input.getBufferStart(),
              input.getBufferSize());
  if (!module.getNamedGlobal(mapName)) {
    return std::unique_ptr<llvm::MemoryBuffer>(std::move(output));
  }
  auto object =
      llvm::object::ObjectFile::createObjectFile(output->getMemBufferRef());
  if (!object) {
    return object.takeError();
  }
  auto& file = **object;
  if (!file.isLittleEndian() || file.getBytesInAddress() != 8) {
    return llvm::createStringError(
        "Exception source indexes require a little-endian 64-bit target");
  }
  auto dwarf = llvm::DWARFContext::create(file);
  const auto functions = sourceFunctions(module);

  /** Locates a symbol in both target address space and the relocatable object
   * buffer. */
  struct SymbolLocation {
    std::uint64_t address, size, section;
    std::size_t offset;
  };

  std::map<std::string, SymbolLocation> symbols;
  for (auto [symbol, size] : llvm::object::computeSymbolSizes(file)) {
    auto name = symbol.getName();
    auto address = symbol.getAddress();
    auto section = symbol.getSection();
    if (!name || !address || !section) {
      if (!name) {
        llvm::consumeError(name.takeError());
      }
      if (!address) {
        llvm::consumeError(address.takeError());
      }
      if (!section) {
        llvm::consumeError(section.takeError());
      }
      continue;
    }
    if (*section == file.section_end()) {
      continue;
    }
    auto content = (*section)->getContents();
    if (!content) {
      llvm::consumeError(content.takeError());
      continue;
    }
    if (content->empty()) {
      continue;
    }
    auto normalized = *name;
    if (file.isMachO()) {
      normalized.consume_front("_");
    }
    const auto within = *address - (*section)->getAddress();
    symbols[normalized.str()] = {
        *address, size, (*section)->getIndex(),
        std::size_t(content->data() - output->getBufferStart()) + within};
  }
  auto found = symbols.find(mapName.str());
  if (found == symbols.end()) {
    return llvm::createStringError("Missing reserved exception source index");
  }
  const auto prefixSize =
      sizeof(runtime::ExceptionSourceMap) +
      functions.size() * sizeof(runtime::ExceptionSourceFunction);
  if (prefixSize > output->getBufferSize() || found->second.size < prefixSize ||
      found->second.offset > output->getBufferSize() - prefixSize) {
    return llvm::createStringError("Truncated exception source index prefix");
  }
  auto* map = reinterpret_cast<runtime::ExceptionSourceMap*>(
      output->getBufferStart() + found->second.offset);
  IndexWriter writer(reinterpret_cast<char*>(map), prefixSize);
  const auto empty = writer.string("");
  const auto labels = throwLabels(module);
  llvm::DILineInfoSpecifier spec(
      llvm::DILineInfoSpecifier::FileLineInfoKind::AbsoluteFilePath,
      llvm::DILineInfoSpecifier::FunctionNameKind::ShortName);
  for (std::size_t index = 0; index < functions.size(); ++index) {
    auto position = symbols.find(functions[index]->getName().str());
    if (position == symbols.end()) {
      continue;
    }
    const auto& symbol = position->second;
    auto lines = dwarf->getLineInfoForAddressRange(
        {symbol.address, symbol.section}, symbol.size, spec);
    std::vector<runtime::ExceptionSourceRow> rows;
    for (std::size_t lineIndex = 0; lineIndex < lines.size(); ++lineIndex) {
      const auto address = lines[lineIndex].first;
      const auto end = lineIndex + 1 < lines.size()
                           ? lines[lineIndex + 1].first
                           : symbol.address + symbol.size;
      if (end <= address || address < symbol.address) {
        continue;
      }
      auto inlining =
          dwarf->getInliningInfoForAddress({address, symbol.section}, spec);
      std::vector<runtime::ExceptionSourceFrame> frames;
      const auto count = std::max(1u, inlining.getNumberOfFrames());
      for (unsigned depth = count; depth; --depth) {
        const auto& info = inlining.getNumberOfFrames()
                               ? inlining.getFrame(depth - 1)
                               : lines[lineIndex].second;
        auto name = info.FunctionName;
        if (name.empty() || name == llvm::DILineInfo::BadString) {
          name = functions[index]->getSubprogram()->getName().str();
        }
        if (llvm::StringRef(name).starts_with("sun_main_exception")) {
          continue;
        }
        if (name.size() > runtime::reportNameLimit + 1) {
          name.resize(runtime::reportNameLimit + 1);
        }
        const auto path = sourcePath(info.FileName);
        auto throwLabel = empty;
        if (depth == 1) {
          if (const auto label = labels.find({path, info.Line});
              label != labels.end()) {
            throwLabel = writer.string(label->second);
          }
        }
        frames.push_back({writer.string(name), writer.string(path), info.Line,
                          info.Column, throwLabel});
      }
      const auto frameOffset = writer.frameChain(frames);
      if (!frameOffset) {
        return llvm::createStringError(
            "Exception source index exceeded its offset format");
      }
      const auto beginOffset = std::uint32_t(address - symbol.address);
      const auto endOffset = std::uint32_t(end - symbol.address);
      if (!rows.empty() && rows.back().end == beginOffset &&
          rows.back().frames == frameOffset &&
          rows.back().frameCount == frames.size()) {
        rows.back().end = endOffset;
      } else {
        rows.push_back({beginOffset, endOffset, frameOffset,
                        std::uint32_t(frames.size())});
      }
    }
    const auto rowOffset =
        writer.reserve(rows.size() * sizeof(runtime::ExceptionSourceRow));
    if (!rowOffset) {
      return llvm::createStringError(
          "Exception source index exceeded its offset format");
    }
    if (!rows.empty()) {
      std::memcpy(writer.bytes.data() + rowOffset, rows.data(),
                  rows.size() * sizeof(runtime::ExceptionSourceRow));
    }
    auto* records = reinterpret_cast<runtime::ExceptionSourceFunction*>(
        writer.bytes.data() + sizeof(*map));
    records[index].size = symbol.size;
    records[index].rows = rowOffset;
    records[index].rowCount = rows.size();
  }
  if (writer.failed) {
    return llvm::createStringError(
        "Exception source strings exceeded their offset format");
  }
  const auto section = module.getNamedGlobal(mapName)->getSection();
  if (section == elfMapSection || section == machoMapSection) {
    auto* header =
        reinterpret_cast<runtime::ExceptionSourceMap*>(writer.bytes.data());
    header->byteSize = writer.used;
    return writeSourceSection(
        file, section, llvm::StringRef(writer.bytes.data(), writer.used));
  }
  if (writer.used > map->byteSize ||
      writer.used > output->getBufferSize() - found->second.offset) {
    return llvm::createStringError(
        "Exception source index exceeded reserved storage");
  }
  std::memcpy(map, writer.bytes.data(), writer.used);
  return std::unique_ptr<llvm::MemoryBuffer>(std::move(output));
}

/** Tracks source indexes alongside JIT resources, including unload and
 * transfer. */
class SourceRegistration final : public llvm::orc::ObjectLinkingLayer::Plugin {
  std::shared_ptr<ExceptionSourceCallbacks> callbacks_;
  std::mutex mutex_;
  std::map<llvm::orc::ResourceKey, std::vector<void*>> maps_;

 public:
  /** Retains callbacks for the particular JIT runtime instance. */
  explicit SourceRegistration(
      std::shared_ptr<ExceptionSourceCallbacks> callbacks)
      : callbacks_(std::move(callbacks)) {}

  /** Waits for relocations before registering function addresses and source
   * data. */
  void modifyPassConfig(
      llvm::orc::MaterializationResponsibility& responsibility,
      llvm::jitlink::LinkGraph& graph,
      llvm::jitlink::PassConfiguration& config) override {
    llvm::orc::ResourceKey key;
    llvm::cantFail(responsibility.withResourceKeyDo(
        [&](auto resource) { key = resource; }));
    config.PrePrunePasses.push_back([](llvm::jitlink::LinkGraph& linked) {
      for (auto* symbol : linked.defined_symbols()) {
        if (symbol->hasName() && (*symbol->getName()).contains(mapName)) {
          symbol->setLive(true);
        }
      }
      return llvm::Error::success();
    });
    config.PostFixupPasses.push_back(
        [this, key](llvm::jitlink::LinkGraph& linked) {
          for (auto* symbol : linked.defined_symbols()) {
            if (!symbol->hasName() || !(*symbol->getName()).contains(mapName)) {
              continue;
            }
            auto* map = symbol->getAddress().toPtr<void*>();
            if (callbacks_->add) {
              std::lock_guard lock(mutex_);
              maps_[key].push_back(map);
            }
          }
          return llvm::Error::success();
        });
  }

  /** Publishes indexes only after target memory has been finalized. */
  llvm::Error notifyEmitted(
      llvm::orc::MaterializationResponsibility& responsibility) override {
    llvm::orc::ResourceKey key;
    llvm::cantFail(responsibility.withResourceKeyDo(
        [&](auto resource) { key = resource; }));
    std::lock_guard lock(mutex_);
    for (auto* map : maps_[key]) {
      callbacks_->add(map);
    }
    return llvm::Error::success();
  }

  /** Removes any indexes whose materialization failed. */
  llvm::Error notifyFailed(
      llvm::orc::MaterializationResponsibility& responsibility) override {
    llvm::orc::ResourceKey key;
    llvm::cantFail(responsibility.withResourceKeyDo(
        [&](auto resource) { key = resource; }));
    return notifyRemovingResources(responsibility.getTargetJITDylib(), key);
  }

  /** Unregisters indexes before their backing JIT allocations disappear. */
  llvm::Error notifyRemovingResources(llvm::orc::JITDylib&,
                                      llvm::orc::ResourceKey key) override {
    std::lock_guard lock(mutex_);
    for (auto* map : maps_[key]) {
      callbacks_->remove(map);
    }
    maps_.erase(key);
    return llvm::Error::success();
  }

  /** Preserves ownership when LLVM transfers code between resource trackers. */
  void notifyTransferringResources(llvm::orc::JITDylib&,
                                   llvm::orc::ResourceKey destination,
                                   llvm::orc::ResourceKey source) override {
    std::lock_guard lock(mutex_);
    auto& target = maps_[destination];
    auto& previous = maps_[source];
    target.insert(target.end(), previous.begin(), previous.end());
    maps_.erase(source);
  }
};

void addExceptionSourceRegistration(
    llvm::orc::ObjectLinkingLayer& layer,
    std::shared_ptr<ExceptionSourceCallbacks> callbacks) {
  layer.addPlugin(std::make_shared<SourceRegistration>(std::move(callbacks)));
}
}  // namespace sun::driver
