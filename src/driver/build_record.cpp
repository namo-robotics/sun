// build_record.cpp — see build_record.h

#include "driver/build_record.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Alignment.h>
#include <llvm/Support/Error.h>
#include <llvm/TargetParser/Triple.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <cstddef>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>

#include "abi/abi_compatibility_checker.h"
#include "moon_bundling/moon.h"
#include "support/error.h"

/** Coordinates compilation, dependency loading, linking, and program execution.
 */
namespace sun::driver {

/** Keeps the implementation helpers in this file private to this translation
 * unit. */
namespace {

constexpr const char* kRecordHeader = "sun-build-record 2";
// Mach-O names a section by segment and section; the reader sees only the
// section part, which is why both spellings end the same way.
constexpr const char* kElfSection = ".sun_build";
constexpr const char* kMachOSection = "__TEXT,__sun_build";
constexpr const char* kMachOSectionName = "__sun_build";

/** Serializes a build record for embedding in a compiled artifact. */
std::string renderRecord(const BuildRecord& record) {
  std::string text = kRecordHeader;
  text += "\nhash=" + record.inputHash;
  text += std::string("\ntests=") + (record.hasTests ? "1" : "0");
  text += std::string("\nexecutable=") + (record.hasExecutable ? "1" : "0");
  text += "\nlisting=" + std::to_string(record.testListingVersion) + "\n";
  return text;
}

/** Reads a build record from its serialized text representation. */
std::optional<BuildRecord> parseRecord(const std::string& text) {
  std::istringstream lines(text);
  std::string line;
  if (!std::getline(lines, line) || line != kRecordHeader) {
    return std::nullopt;
  }
  BuildRecord record;
  while (std::getline(lines, line)) {
    const size_t equals = line.find('=');
    if (equals == std::string::npos) {
      continue;
    }
    const std::string key = line.substr(0, equals);
    const std::string value = line.substr(equals + 1);
    if (key == "hash") {
      record.inputHash = value;
    }
    if (key == "tests") {
      record.hasTests = value == "1";
    }
    if (key == "listing" && value == "1") {
      record.testListingVersion = 1;
    }
    if (key == "executable") {
      record.hasExecutable = value == "1";
    }
  }
  if (record.inputHash.empty()) {
    return std::nullopt;
  }
  return record;
}

}  // namespace

/** Stores build provenance in the generated LLVM module. */
void embedBuildRecord(llvm::Module& module, const BuildRecord& record) {
  auto* data = llvm::ConstantDataArray::getString(
      module.getContext(), renderRecord(record), /*AddNull=*/false);
  auto* global = new llvm::GlobalVariable(module, data->getType(),
                                          /*isConstant=*/true,
                                          llvm::GlobalValue::InternalLinkage,
                                          data, "sun.build_record");
  const llvm::Triple triple(module.getTargetTriple());
  global->setSection(triple.isOSBinFormatMachO() ? kMachOSection : kElfSection);
  global->setAlignment(llvm::Align(1));
  // Nothing refers to the record, so without this the optimizer and the
  // linker would both be right to drop it.
  llvm::appendToUsed(module, {global});
}

/** Reads build provenance from a compiled artifact. */
std::optional<BuildRecord> readBuildRecord(const std::string& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  if (std::filesystem::path(path).extension() == ".moon") {
    try {
      auto reader = sun::moon_bundling::MoonReader::open(path);
      if (!reader || !reader->getLibrary().has_has_tests()) {
        return std::nullopt;
      }
      const auto& library = reader->getLibrary();
      return BuildRecord{library.content_hash(), library.has_tests(), false};
    } catch (const std::exception&) {
      return std::nullopt;
    }
  }
  auto binary = llvm::object::ObjectFile::createObjectFile(path);
  if (!binary) {
    llvm::consumeError(binary.takeError());
    return std::nullopt;
  }
  for (const auto& section : binary->getBinary()->sections()) {
    auto name = section.getName();
    if (!name) {
      llvm::consumeError(name.takeError());
      continue;
    }
    if (*name != kElfSection && *name != kMachOSectionName) {
      continue;
    }
    auto contents = section.getContents();
    if (!contents) {
      llvm::consumeError(contents.takeError());
      return std::nullopt;
    }
    return parseRecord(contents->str());
  }
  return std::nullopt;
}

/** Reads the recorded input digest from a Moon library. */
std::optional<std::string> readMoonInputHash(const std::string& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  // A bundle in another format version cannot be opened, and was certainly
  // not built from the current inputs: report no digest so it is rebuilt.
  std::unique_ptr<sun::moon_bundling::MoonReader> reader;
  try {
    reader = sun::moon_bundling::MoonReader::open(path);
    if (reader) {
      sun::abi::CompilationContext context{
          reader->getTargetTriple(), sun::abi::NativeExecution::NativeLink};
      context.producerWarnings = false;
      context.exceptionTraceDepth = sun::abi::AbiCompatibilityChecker::current()
                                        .context()
                                        .exceptionTraceDepth;
      sun::abi::AbiCompatibilityChecker checker(std::move(context));
      checker.validate(*reader);
    }
  } catch (const sun::support::SunError&) {
    return std::nullopt;
  }
  if (!reader) {
    return std::nullopt;
  }
  const auto modules = reader->listModules();
  const auto* first =
      modules.empty() ? nullptr : reader->getMetadata(modules[0]);
  if (!first || first->content_hash().empty()) {
    return std::nullopt;
  }
  return first->content_hash();
}

}  // namespace sun::driver
