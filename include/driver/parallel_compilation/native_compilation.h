/** Experimental native compilation units and isolated backend workers. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/** Declares LLVM modules without exposing their implementation. */
namespace llvm {
class Module;
}

/** Coordinates native compilation and linking. */
namespace sun::driver {
struct LinkOptions;
}  // namespace sun::driver

/** Partitions executable modules and schedules isolated native compilation. */
namespace sun::driver::parallel_compilation {

/** Returns the machine-independent partition policy for artifact cache keys.
 * The instruction budget is included; scheduling settings are excluded. */
std::string nativePartitionPolicy();

/** Chooses worker concurrency from a CPU and memory snapshot.
 * For example, auto reserves memory for each optimizer and leaves headroom.
 * @param cores Number of CPUs available to the process.
 * @param serializedBytes Combined serialized input size, used to estimate
 * memory.
 * @param memory Available bytes, or zero if unknown.
 * @param requested Explicit worker limit; zero selects automatic memory
 * limiting.
 * @return Positive concurrency capped by CPUs and the selected policy. */
unsigned planNativeCompilationWorkers(unsigned cores, size_t serializedBytes,
                                      uint64_t memory, unsigned requested = 0);

/** Partitions definitions before optimization, with one owner per definition.
 * For example, two units can optimize different source files independently.
 * Unsupported LLVM constructs produce a compilation diagnostic.
 * @param module Combined module; local symbol names and linkage are modified.
 * @param instructionBudget Soft instruction limit per unit; zero selects the
 * configured budget. Oversized functions remain intact in dedicated units.
 * @param importBodies Uses ThinLTO summaries and function importing to enable
 * cross-unit optimization without emitting duplicate definitions.
 * @return Serialized units, each readable into an independent LLVM context. */
std::vector<std::string> partitionCompilationUnits(
    llvm::Module& module, unsigned instructionBudget = 0,
    bool importBodies = false);

/** Optimizes isolated units, emits their objects, and links one executable.
 * For example, --jobs=2 schedules the size-based units over at most two
 * workers. Worker count does not affect partition assignment.
 * @param module Finalized, pruned, unoptimized executable IR with exception
 * runtime storage already defined.
 * @param outputPath Destination executable.
 * @param errorMsg Receives backend or linker failures.
 * @param keepObjects Whether to retain intermediate objects.
 * @param options Native linker settings and archives.
 * @param optimize Whether to optimize IR and machine code.
 * @return True when all units and the final link succeed. */
bool compileNativeExecutable(llvm::Module& module,
                             const std::string& outputPath,
                             std::string& errorMsg, bool keepObjects,
                             const LinkOptions& options, bool optimize);
}  // namespace sun::driver::parallel_compilation
