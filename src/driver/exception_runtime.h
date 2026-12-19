/** Connects generated exception storage to the shared native runtime. */
#pragma once
#include <memory>
#include <string>

/** Forward declarations for the native object generator. */
namespace llvm {
class Module;
}

/** Prepares exception support before generated code can execute. */
namespace sun::driver {
/** Defines the exception depth constant and TLS storage in its owning module.
 * For example, prepare the combined executable module before partitioning so
 * all emitted units share one definition. Standalone objects prepare their own
 * storage; portable Moon modules do not.
 * @param module Module that owns the native exception storage.
 * @param error Receives invalid trace-depth metadata diagnostics.
 * @return True when storage is ready; existing globals are preserved. */
bool defineExceptionRuntimeStorage(llvm::Module& module, std::string& error);
/** Links isolated JIT storage against the runtime archive; null selects the
 * host runtime. */
std::shared_ptr<void> loadExceptionRuntime(unsigned depth);
}  // namespace sun::driver
