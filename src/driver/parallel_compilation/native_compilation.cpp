/** Partitions executable IR and runs independent native backend workers. */
#include "driver/parallel_compilation/native_compilation.h"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/ScopeExit.h>
#include <llvm/Analysis/ModuleSummaryAnalysis.h>
#include <llvm/Analysis/ProfileSummaryInfo.h>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/Attributes.h>
#include <llvm/IR/Constant.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/DiagnosticInfo.h>
#include <llvm/IR/DiagnosticPrinter.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/InstrTypes.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Metadata.h>
#include <llvm/IR/ModuleSummaryIndex.h>
#include <llvm/IR/Verifier.h>
#include <llvm/LTO/LTO.h>
#include <llvm/Support/Casting.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/IPO/FunctionImport.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Transforms/Utils/FunctionImportUtils.h>
#include <llvm/Transforms/Utils/ValueMapper.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "support/terminal.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_binding.h"
#ifdef __linux__
#include <sched.h>
#endif

#include "codegen/codegen.h"
#include "driver/compiler.h"
#include "support/content_hash.h"
#include "support/error.h"
#include "support/timing/scoped_native_compilation_unit.h"

/** Partitions executable modules and schedules isolated native compilation. */
namespace sun::driver::parallel_compilation {
/** Keeps experimental scheduling and serialization details private. */
namespace {
/** Reads a bounded positive experimental setting, using fallback when absent.
 */
unsigned setting(const char* name, unsigned fallback, unsigned maximum = 256) {
  const char* text = std::getenv(name);
  if (!text) {
    return fallback;
  }
  unsigned value = 0;
  auto end = text + std::char_traits<char>::length(text);
  auto parsed = std::from_chars(text, end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || value == 0 ||
      value > maximum) {
    sun::support::logAndThrowError(std::string(name) +
                                   " must be an integer between 1 and " +
                                   std::to_string(maximum));
  }
  return value;
}

/** Serializes one module without sharing LLVM objects with workers. */
std::string serialize(const llvm::Module& module) {
  sun::support::TimingStage serializationTiming(
      sun::support::timing_stages::SerializeCompilationUnit);
  std::string bytes;
  llvm::raw_string_ostream stream(bytes);
  llvm::WriteBitcodeToFile(module, stream);
  return bytes;
}

#ifdef __linux__
/** Lists visible cgroup v2 ancestors, from the process group to the mount root.
 * Namespace-relative paths outside the mount are limited to the visible root.
 * @return Paths whose CPU or memory limits may constrain this process. */
std::vector<std::filesystem::path> cgroupAncestors() {
  std::ifstream groups("/proc/self/cgroup");
  std::string line;
  while (std::getline(groups, line)) {
    if (!line.starts_with("0::")) {
      continue;
    }
    const auto root = std::filesystem::path("/sys/fs/cgroup");
    auto path = (root / std::filesystem::path(line.substr(3)).relative_path())
                    .lexically_normal();
    const auto relative = path.lexically_relative(root);
    if (relative.empty() || relative.begin()->string() == "..") {
      path = root;
    }
    std::vector<std::filesystem::path> ancestors;
    while (true) {
      ancestors.push_back(path);
      if (path == root) {
        return ancestors;
      }
      path = path.parent_path();
    }
  }
  return {};
}
#endif

/** Counts usable CPUs, respecting affinity and visible Linux CPU quotas.
 * For example, a process restricted to four CPUs defaults to four workers.
 * Platforms without affinity discovery use the hardware concurrency count.
 * @return At least one usable CPU. */
unsigned availableCores() {
  unsigned cpus = std::max(1u, std::thread::hardware_concurrency());
#ifdef __linux__
  cpu_set_t affinity;
  CPU_ZERO(&affinity);
  if (sched_getaffinity(0, sizeof(affinity), &affinity) == 0) {
    cpus = std::max(1, CPU_COUNT(&affinity));
  }
  for (const auto& path : cgroupAncestors()) {
    std::ifstream cpu(path / "cpu.max");
    uint64_t quota = 0, period = 0;
    if (cpu >> quota >> period && period) {
      cpus = static_cast<unsigned>(
          std::min(uint64_t{cpus}, std::max(uint64_t{1}, quota / period)));
    }
  }
#endif
  return cpus;
}

/** Reads available memory, including visible Linux cgroup memory limits.
 * @return Available bytes, or zero when discovery is unavailable. */
uint64_t availableMemory() {
  uint64_t memory = 0;
#ifdef __linux__
  std::ifstream meminfo("/proc/meminfo");
  std::string line;
  while (std::getline(meminfo, line)) {
    if (line.starts_with("MemAvailable:")) {
      std::istringstream input(line.substr(13));
      input >> memory;
      memory *= 1024;
    }
  }
  for (const auto& path : cgroupAncestors()) {
    std::ifstream maximum(path / "memory.max");
    std::ifstream current(path / "memory.current");
    uint64_t limit = 0, used = 0;
    if (maximum >> limit && current >> used) {
      memory = std::min(memory, limit > used ? limit - used : 0);
    }
  }
#endif
  return memory;
}

/** Finds definitions referenced from another unit through constant operands.
 * For example, a vtable initializer can reference a method in another unit.
 * @param value Constant operand to inspect.
 * @param unit Owner of the instruction or initializer containing the operand.
 * @param owners Definition ownership established by the planner.
 * @param visited Constants already inspected for this referencing unit.
 * @param shared Receives definitions that require externally linkable names. */
void findCrossUnitReferences(
    const llvm::Constant* value, unsigned unit,
    const std::map<const llvm::GlobalValue*, unsigned>& owners,
    std::set<const llvm::Constant*>& visited,
    std::set<const llvm::GlobalValue*>& shared) {
  if (!visited.insert(value).second) {
    return;
  }
  if (const auto* global = llvm::dyn_cast<llvm::GlobalValue>(value)) {
    auto found = owners.find(global);
    if (found != owners.end() && found->second != unit) {
      shared.insert(global);
    }
    return;
  }
  for (const auto& operand : value->operands()) {
    if (const auto* constant = llvm::dyn_cast<llvm::Constant>(operand)) {
      findCrossUnitReferences(constant, unit, owners, visited, shared);
    }
  }
}

/** Owns the read-only combined ThinLTO index shared by backend workers.
 * For example, two workers can import different helpers from the same unit
 * without sharing LLVM contexts or mutable modules. */
struct ThinLTOPlan {
  llvm::ModuleSummaryIndex index{false};
  std::map<std::string, std::string> inputs;
  llvm::DenseMap<llvm::StringRef, llvm::GVSummaryMapTy> definitions;
  llvm::FunctionImporter::ImportListsTy imports;

  /** Builds summaries and selects imports before any backend workers start.
   * @param units Serialized modules with one emitted owner per definition. */
  explicit ThinLTOPlan(const std::vector<std::string>& units) {
    TimingStage planningTiming(TimingStages::PlanThinLTOImports);
    for (size_t unit = 0; unit < units.size(); ++unit) {
      llvm::LLVMContext context;
      auto parsed = llvm::parseBitcodeFile(
          llvm::MemoryBufferRef(units[unit], "unit"), context);
      if (!parsed) {
        sun::support::logAndThrowError(llvm::toString(parsed.takeError()));
      }
      auto& module = **parsed;
      const auto name = "sun-unit-" + std::to_string(unit);
      module.setModuleIdentifier(name);
      module.setSourceFileName(name);
      unsigned anonymous = 0;
      for (auto& value : module.global_values()) {
        if (!value.hasName()) {
          value.setName("__sun_anonymous_" + std::to_string(anonymous++));
        }
      }
      llvm::ProfileSummaryInfo profile(module);
      auto summary = llvm::buildModuleSummaryIndex(module, nullptr, &profile);
      std::string bytes;
      llvm::raw_string_ostream output(bytes);
      llvm::WriteBitcodeToFile(module, output, false, &summary, true);
      auto [entry, inserted] = inputs.emplace(name, std::move(bytes));
      if (auto error = llvm::readModuleSummaryIndex(
              llvm::MemoryBufferRef(entry->second, entry->first), index)) {
        sun::support::logAndThrowError(llvm::toString(std::move(error)));
      }
    }
    index.collectDefinedGVSummariesPerModule(definitions);
    llvm::DenseMap<llvm::StringRef, llvm::FunctionImporter::ExportSetTy>
        exports;
    /** Partitioning already guarantees a single prevailing definition. */
    auto prevailing = [](llvm::GlobalValue::GUID,
                         const llvm::GlobalValueSummary*) { return true; };
    llvm::ComputeCrossModuleImport(index, definitions, prevailing, imports,
                                   exports);
    llvm::thinLTOInternalizeAndPromoteInIndex(
        index,
        /** Preserve native entry points and cross-unit references. */
        [&](llvm::StringRef name, llvm::ValueInfo value) {
          auto* summary =
              definitions.find(name)->second.lookup(value.getGUID());
          return exports[name].contains(value) ||
                 (summary &&
                  !llvm::GlobalValue::isLocalLinkage(summary->linkage()));
        },
        prevailing);
  }

  /** Loads a unit and imports LLVM-selected bodies into the caller's context.
   * For example, an imported accessor can be inlined by this unit's optimizer.
   * @param unit Stable partition number.
   * @param context LLVM context owned exclusively by the current worker.
   * @return Module with promoted exports and optimization-only imports. */
  std::unique_ptr<llvm::Module> loadUnit(unsigned unit,
                                         llvm::LLVMContext& context) const {
    const auto name = "sun-unit-" + std::to_string(unit);
    /** Loads each import into the destination's isolated LLVM context. */
    auto loader = [&](llvm::StringRef identifier)
        -> llvm::Expected<std::unique_ptr<llvm::Module>> {
      auto found = inputs.find(identifier.str());
      if (found == inputs.end()) {
        return llvm::createStringError("Unknown ThinLTO unit");
      }
      return llvm::parseBitcodeFile(
          llvm::MemoryBufferRef(found->second, found->first), context);
    };
    auto parsed = loader(name);
    if (!parsed) {
      sun::support::logAndThrowError(llvm::toString(parsed.takeError()));
    }
    TimingStage importTiming(TimingStages::ImportThinLTOFunctions);
    llvm::renameModuleForThinLTO(**parsed, index, false);
    llvm::thinLTOFinalizeInModule(**parsed, definitions.find(name)->second,
                                  false);
    llvm::FunctionImporter importer(index, loader, false);
    auto imported = importer.importFunctions(**parsed, imports.lookup(name));
    if (!imported) {
      sun::support::logAndThrowError(llvm::toString(imported.takeError()));
    }
    if (llvm::verifyModule(**parsed, &llvm::errs())) {
      sun::support::logAndThrowError("Invalid ThinLTO compilation unit");
    }
    return std::move(*parsed);
  }

  /** Returns the total serialized input size used for memory estimates. */
  size_t serializedBytes() const {
    size_t bytes = 0;
    for (const auto& [name, input] : inputs) {
      bytes += input.size();
    }
    return bytes;
  }
};

/** Materializes ThinLTO imports for partition inspection outside the workers.
 * @param units Serialized modules with one emitted owner per definition.
 * @return Units containing LLVM-selected optimization-only imports. */
std::vector<std::string> importThinLTOBodies(
    const std::vector<std::string>& units) {
  ThinLTOPlan plan(units);
  std::vector<std::string> result;
  for (size_t unit = 0; unit < units.size(); ++unit) {
    llvm::LLVMContext context;
    result.push_back(serialize(*plan.loadUnit(unit, context)));
  }
  return result;
}

/** Collects LLVM messages without interleaving output from worker threads. */
struct UnitDiagnostics {
  std::string text;
  bool failed = false;
};

/** Retains a diagnostic in the unit that owns the emitting LLVM context. */
void recordDiagnostic(const llvm::DiagnosticInfo* info, void* opaque) {
  auto& diagnostic = *static_cast<UnitDiagnostics*>(opaque);
  diagnostic.failed |= info->getSeverity() == llvm::DS_Error;
  llvm::raw_string_ostream output(diagnostic.text);
  llvm::DiagnosticPrinterRawOStream printer(output);
  info->print(printer);
  output << "\n";
}
}  // namespace

unsigned planNativeCompilationWorkers(unsigned cores, size_t serializedBytes,
                                      uint64_t memory, unsigned requested) {
  cores = std::max(1u, cores);
  if (requested) {
    return std::min(cores, requested);
  }
  constexpr uint64_t minimumReserve = uint64_t{512} * 1024 * 1024;
  constexpr uint64_t expansion = 64;
  constexpr auto maximum = std::numeric_limits<uint64_t>::max();
  const uint64_t estimate = serializedBytes > maximum / expansion
                                ? maximum
                                : uint64_t{serializedBytes} * expansion;
  const uint64_t reserve = std::max(minimumReserve, estimate);
  return static_cast<unsigned>(
      std::max(uint64_t{1}, std::min(uint64_t{cores}, memory / 2 / reserve)));
}

/** Reads the soft instruction budget independently of worker scheduling. */
static unsigned partitionSize() {
  return setting("SUN_CODEGEN_PARTITION_SIZE", 10000,
                 std::numeric_limits<unsigned>::max());
}

std::string nativePartitionPolicy() {
  return "size-v1:" + std::to_string(partitionSize());
}

std::vector<std::string> partitionCompilationUnits(llvm::Module& module,
                                                   unsigned instructionBudget,
                                                   bool importBodies) {
  const size_t target = instructionBudget ? instructionBudget : partitionSize();
  std::map<std::string, std::vector<llvm::Function*>> sources;
  size_t total = 0;
  size_t definitions = 0;
  std::vector<llvm::Function*> oversized;
  for (auto& function : module) {
    if (function.isDeclaration()) {
      continue;
    }
    if (function.getInstructionCount() > target) {
      oversized.push_back(&function);
      continue;
    }
    std::string owner = function.getName().str();
    if (auto* debug = function.getSubprogram()) {
      if (auto* file = debug->getFile()) {
        owner = (file->getDirectory() + "/" + file->getFilename()).str();
      }
    }
    sources[owner].push_back(&function);
    ++definitions;
    total += std::max<size_t>(1, function.getInstructionCount());
  }
  const unsigned ordinaryCount = static_cast<unsigned>(
      std::min(definitions, total / target + (total % target != 0)));
  const unsigned count =
      std::max(1u, ordinaryCount + static_cast<unsigned>(oversized.size()));
  if (count == 1) {
    return {serialize(module)};
  }
  // These constructs require additional co-location rules. Never silently
  // produce a potentially incorrect executable for unsupported imported IR.
  if (!module.alias_empty() || !module.ifunc_empty() ||
      !module.getModuleInlineAsm().empty()) {
    sun::support::logAndThrowError(
        "Experimental compilation units do not support aliases, ifuncs, or "
        "module assembly; increase --partition-size to keep the module in "
        "one unit");
  }
  for (const auto& function : module) {
    if (function.hasComdat()) {
      sun::support::logAndThrowError(
          "Experimental compilation units do not support COMDAT; "
          "increase --partition-size to keep the module in one unit");
    }
    for (const auto& block : function) {
      if (block.hasAddressTaken()) {
        sun::support::logAndThrowError(
            "Experimental compilation units do not support block addresses; "
            "increase --partition-size to keep the module in one unit");
      }
    }
  }
  for (const auto& global : module.globals()) {
    if (global.hasComdat()) {
      sun::support::logAndThrowError(
          "Experimental compilation units do not support COMDAT; "
          "increase --partition-size to keep the module in one unit");
    }
  }

  std::vector<size_t> sizes(count);
  std::map<const llvm::GlobalValue*, unsigned> owners;
  for (auto& global : module.globals()) {
    owners[&global] = 0;
  }
  for (auto& [source, functions] : sources) {
    std::sort(
        functions.begin(), functions.end(),
        /** Gives source groups a stable order independent of insertion. */
        [](const auto* a, const auto* b) {
          return a->getName() < b->getName();
        });
    unsigned unit =
        std::min_element(sizes.begin(), sizes.begin() + ordinaryCount) -
        sizes.begin();
    size_t groupSize = 0;
    for (auto* function : functions) {
      const size_t size = std::max<size_t>(1, function->getInstructionCount());
      if (groupSize && groupSize + size > target) {
        unit = std::min_element(sizes.begin(), sizes.begin() + ordinaryCount) -
               sizes.begin();
        groupSize = 0;
      }
      // Prefer an already assigned direct caller/callee when its unit still
      // has room. This preserves some application/library inlining.
      if (!groupSize) {
        std::vector<unsigned> connections(count);
        for (const auto& block : *function) {
          for (const auto& instruction : block) {
            if (const auto* call =
                    llvm::dyn_cast<llvm::CallBase>(&instruction)) {
              auto found = owners.find(call->getCalledFunction());
              if (found != owners.end()) {
                ++connections[found->second];
              }
            }
          }
        }
        for (unsigned candidate = 0; candidate < ordinaryCount; ++candidate) {
          if (sizes[candidate] + size <= target &&
              connections[candidate] > connections[unit]) {
            unit = candidate;
          }
        }
      }
      owners[function] = unit;
      sizes[unit] += size;
      groupSize += size;
    }
  }

  std::sort(
      oversized.begin(), oversized.end(),
      /** Orders dedicated units independently of module insertion order. */
      [](const auto* a, const auto* b) { return a->getName() < b->getName(); });
  for (size_t index = 0; index < oversized.size(); ++index) {
    const unsigned unit = ordinaryCount + static_cast<unsigned>(index);
    owners[oversized[index]] = unit;
    sizes[unit] = oversized[index]->getInstructionCount();
  }

  std::set<const llvm::GlobalValue*> shared;
  std::vector<std::set<const llvm::Constant*>> visited(count);
  for (const auto& global : module.globals()) {
    if (global.hasInitializer()) {
      findCrossUnitReferences(global.getInitializer(), 0, owners, visited[0],
                              shared);
    }
  }
  for (const auto& function : module) {
    if (function.isDeclaration()) {
      continue;
    }
    const auto unit = owners.at(&function);
    for (const auto& operand : function.operands()) {
      if (const auto* constant = llvm::dyn_cast<llvm::Constant>(operand)) {
        findCrossUnitReferences(constant, unit, owners, visited[unit], shared);
      }
    }
    for (const auto& block : function) {
      for (const auto& instruction : block) {
        for (const auto& operand : instruction.operands()) {
          if (const auto* constant = llvm::dyn_cast<llvm::Constant>(operand)) {
            findCrossUnitReferences(constant, unit, owners, visited[unit],
                                    shared);
          }
        }
      }
    }
  }

  // Distinct private constants must retain distinct addresses across units.
  // A digest prevents promoted locals colliding with native archive symbols.
  const std::string prefix =
      "__sun_unit_" + sun::support::blake3Hex(serialize(module)) + "_";
  unsigned anonymous = 0;
  for (auto& value : module.global_values()) {
    if (value.hasLocalLinkage() && shared.contains(&value)) {
      value.setName(prefix + std::to_string(anonymous++) + "_" +
                    value.getName().str());
      value.setLinkage(llvm::GlobalValue::ExternalLinkage);
      value.setVisibility(llvm::GlobalValue::HiddenVisibility);
    }
  }
  std::vector<std::string> result;
  for (unsigned unit = 0; unit < count; ++unit) {
    if (unit != 0 && sizes[unit] == 0) {
      continue;
    }
    llvm::ValueToValueMapTy values;
    TimingStage cloneTiming(TimingStages::CloneCompilationUnit);
    auto partition = llvm::CloneModule(
        module, values,
        /** Retains each definition only in its assigned unit. */
        [&](const llvm::GlobalValue* value) {
          auto found = owners.find(value);
          return found != owners.end() && found->second == unit;
        });
    cloneTiming.finish();
    std::string diagnostic;
    llvm::raw_string_ostream stream(diagnostic);
    if (llvm::verifyModule(*partition, &stream)) {
      sun::support::logAndThrowError("Invalid compilation unit: " + diagnostic);
    }
    result.push_back(serialize(*partition));
  }
  return importBodies ? importThinLTOBodies(result) : result;
}

bool compileNativeExecutable(llvm::Module& module,
                             const std::string& outputPath,
                             std::string& errorMsg, bool keepObjects,
                             const LinkOptions& options, bool optimize) {
  TimingStage parallelTiming(TimingStages::ParallelNativeCompilation);
  // Partition boundaries prevent inlining from retaining caller locations.
  // Keep physical callers when source traces are enabled, and keep the native
  // adapter from swallowing source functions into an unindexed body.
  auto* depth = llvm::mdconst::dyn_extract_or_null<llvm::ConstantInt>(
      module.getModuleFlag("sun.exceptions.trace_depth"));
  if (!depth || !depth->isZero()) {
    for (auto& function : module) {
      if (!function.isDeclaration()) {
        function.addFnAttr("disable-tail-calls", "true");
      }
    }
    if (auto* main = module.getFunction("main");
        main && !main->getSubprogram()) {
      main->addFnAttr(llvm::Attribute::NoInline);
      main->addFnAttr(llvm::Attribute::OptimizeNone);
    }
  }
  TimingStage partitionTiming(TimingStages::PartitionCompilationUnits);
  auto units = partitionCompilationUnits(module);
  std::unique_ptr<ThinLTOPlan> thinPlan;
  if (optimize && units.size() > 1) {
    thinPlan = std::make_unique<ThinLTOPlan>(units);
    // The plan owns the summary-bearing bitcode; discard the earlier copies.
    for (auto& unit : units) {
      std::string().swap(unit);
    }
  }
  partitionTiming.finish();
  size_t bytes = 0;
  for (const auto& unit : units) {
    bytes += unit.size();
  }
  if (thinPlan) {
    bytes = thinPlan->serializedBytes();
  }
  const unsigned cores = availableCores();
  const char* configuredWorkers = std::getenv("SUN_CODEGEN_WORKERS");
  const unsigned requested =
      !configuredWorkers || std::string_view(configuredWorkers) == "auto"
          ? 0
          : setting("SUN_CODEGEN_WORKERS", 0);
  const unsigned workers =
      std::min(static_cast<unsigned>(units.size()),
               planNativeCompilationWorkers(
                   cores, bytes, requested ? 0 : availableMemory(), requested));
  const auto container = sun::support::TimingBinding::current();
  if (container.currentSession && container.currentStageId) {
    container.currentSession->recordNativeCompilation(
        container.currentStageId, units.size(), workers, bytes);
  }
  sun::support::messageStream("info")
      << "Experimental native compilation: " << units.size() << " units, "
      << workers << " workers, " << bytes << " serialized bytes\n";

  bool debugInfo = false;
  if (auto* metadata = module.getNamedMetadata("llvm.dbg.cu")) {
    for (auto* unit : metadata->operands()) {
      debugInfo |= llvm::cast<llvm::DICompileUnit>(unit)->getEmissionKind() ==
                   llvm::DICompileUnit::FullDebug;
    }
  }
  std::vector<std::string> paths, errors(units.size());
  std::vector<UnitDiagnostics> diagnostics(units.size());
  for (size_t i = 0; i < units.size(); ++i) {
    paths.push_back(outputPath + ".unit-" + std::to_string(i) + ".o");
  }
  auto cleanup = llvm::make_scope_exit(
      /** Removes partial outputs on failure and completed temporary objects. */
      [&] {
        if (!keepObjects) {
          for (const auto& path : paths) {
            std::remove(path.c_str());
          }
        }
      });
  // Initialize LLVM target registries and each pass manager on the main thread.
  std::vector<std::unique_ptr<sun::codegen::CodegenContext>> contexts;
  for (size_t i = 0; i < units.size(); ++i) {
    contexts.push_back(std::make_unique<sun::codegen::CodegenContext>(
        "native_unit", nullptr, nullptr, module.getTargetTriple(), debugInfo,
        optimize));
  }
  const auto timing = sun::support::TimingBinding::current();
  std::atomic<size_t> next{0};
  std::vector<std::jthread> threads;
  for (unsigned worker = 0; worker < workers; ++worker) {
    threads.emplace_back(
        /** Runs isolated units and retains failures in deterministic unit
           order. */
        [&, worker] {
          sun::support::TimingBinding binding(timing);
          for (size_t unit = next.fetch_add(1); unit < units.size();
               unit = next.fetch_add(1)) {
            sun::support::ScopedNativeCompilationUnit unitTiming(unit, worker);
            auto releaseContext = llvm::make_scope_exit(
                /** Releases the isolated context on success and all error
                   paths. */
                [&] { contexts[unit].reset(); });
            try {
              auto& context = *contexts[unit];
              context.context->setDiagnosticHandlerCallBack(
                  recordDiagnostic, &diagnostics[unit], true);
              TimingStage readTiming(TimingStages::DeserializeCompilationUnit);
              std::unique_ptr<llvm::Module> isolated;
              if (thinPlan) {
                isolated = thinPlan->loadUnit(unit, *context.context);
              } else {
                auto parsed = llvm::parseBitcodeFile(
                    llvm::MemoryBufferRef(units[unit], "native_unit"),
                    *context.context);
                if (!parsed) {
                  errors[unit] = llvm::toString(parsed.takeError());
                  continue;
                }
                isolated = std::move(*parsed);
              }
              readTiming.finish();
              if (optimize) {
                TimingStage optimizeTiming(TimingStages::Optimize);
                context.mpm->run(*isolated, *context.mam);
              }
              if (!emitObjectFile(*isolated, paths[unit], errors[unit],
                                  optimize) &&
                  errors[unit].empty()) {
                errors[unit] = "Object emission failed";
              }
            } catch (const std::exception& error) {
              errors[unit] = error.what();
            }
          }
        });
  }
  threads.clear();
  for (size_t unit = 0; unit < errors.size(); ++unit) {
    if (diagnostics[unit].failed) {
      errors[unit] += diagnostics[unit].text;
    } else if (!diagnostics[unit].text.empty()) {
      sun::support::messageStream("warning")
          << "Compilation unit " << unit << ": " << diagnostics[unit].text;
    }
    if (!errors[unit].empty()) {
      errorMsg =
          "Compilation unit " + std::to_string(unit) + ": " + errors[unit];
      return false;
    }
  }
  if (!linkExecutable(paths, outputPath, errorMsg, options, debugInfo)) {
    return false;
  }
  if (debugInfo && effectiveLinkTriple(options.targetTriple).isOSDarwin()) {
    keepObjects = true;
  }
  return true;
}
}  // namespace sun::driver::parallel_compilation
