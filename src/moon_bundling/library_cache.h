#pragma once

#include <llvm/TargetParser/Triple.h>

#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "moon_bundling/moon.h"

/** Builds and loads compiled Moon libraries and their declaration metadata. */
namespace sun::moon_bundling {

/**
 * Whether two triples name the same operating system for bundle-matching
 * purposes. Struct layouts and ABI decisions are baked into a bundle's
 * bitcode per OS as well as per architecture, so an aarch64-linux bundle
 * must never stand in for an arm64 macOS target. Apple triples spell the
 * same system several ways (darwin, macosx), which is why this is not a
 * plain getOS() comparison; both sides are normalized first because the
 * common three-part spelling "aarch64-linux-gnu" would otherwise parse with
 * an unknown OS. Environment (gnu vs musl) is deliberately not compared:
 * those layouts are compatible.
 */
inline bool sameOsFamily(const llvm::Triple& rawA, const llvm::Triple& rawB) {
  llvm::Triple a(llvm::Triple::normalize(rawA.str()));
  llvm::Triple b(llvm::Triple::normalize(rawB.str()));
  if (a.isOSDarwin() || b.isOSDarwin()) {
    return a.isOSDarwin() && b.isOSDarwin();
  }
  return a.getOS() == b.getOS();
}

/**
 * Global cache for precompiled .moon bundles
 * Singleton for retaining explicitly registered libraries and loading modules
 */
class LibraryCache {
 public:
  /**
   * Get the singleton instance
   */
  static LibraryCache& instance();

  /**
   * Add a specific .moon bundle file
   * @param bundlePath Path to a .moon file
   */
  void addBundle(const std::filesystem::path& bundlePath);
  /** Registers the exact validated snapshot, replacing stale bytes at its path.
   */
  void addBundle(std::unique_ptr<MoonReader> reader);

  /** Forgets readers for a replaced bundle after its previous compilation ends.
   * Other explicitly registered bundles remain available. */
  void invalidateBundle(const std::filesystem::path& bundlePath);

  /**
   * Check if a precompiled module exists
   * @param moduleKey The module key (source hash)
   */
  bool hasModule(const std::string& moduleKey);

  /**
   * Get metadata for a module
   * @param moduleKey The module key (source hash)
   * @return Metadata, or nullptr if not found
   */
  const moon::ModuleMetadata* getMetadata(const std::string& moduleKey);

  /**
   * Load a module's LLVM bitcode
   * @param moduleKey The module key (source hash)
   * @param context LLVM context to create module in
   * @return LLVM module, or nullptr if not found/failed
   */
  std::unique_ptr<llvm::Module> loadModule(const std::string& moduleKey,
                                           llvm::LLVMContext& context);

  /**
   * Identity of the bitcode region backing a module; modules sharing a code
   * image share it. Empty if the module is unknown.
   */
  std::string getBitcodeId(const std::string& moduleKey);

  /**
   * Clear all cached data
   */
  void clear();

  /**
   * Find the bundle containing a module (for error reporting)
   */
  MoonReader* findBundleForModule(const std::string& moduleKey);

  /**
   * Extract the native static archives carried by the bundles providing
   * these modules into destDir, as `<archive set hash>/<file name>` so two
   * versions of one library never collide and the parent directory names
   * the hash their symbols carry. An archive carried by several bundles
   * with identical contents is extracted once.
   * @return extracted archive paths, in bundle then manifest order
   */
  std::vector<std::string> extractNativeArchives(
      const std::set<std::string>& moduleKeys,
      const std::filesystem::path& destDir);

  /**
   * Set the compilation target. When several registered bundles claim the
   * same module (e.g. the host build/stdlib.moon and the cross
   * build/aarch64-linux-gnu/stdlib.moon), the one compiled for this target
   * wins. Empty means the host. Driver setup can retain preflight state by
   * disabling the default checker reset.
   */
  void setTargetTriple(const std::string& triple, bool resetChecker = true);

  /**
   * The compilation target set above (empty = host).
   */
  const std::string& getTargetTriple() const { return targetTriple_; }

 private:
  /** Creates an instance with its default state. */
  LibraryCache() = default;
  /** Disallows copying so the owned state cannot be duplicated. */
  LibraryCache(const LibraryCache&) = delete;
  /** Disallows assignment so ownership and object identity cannot be
   * duplicated. */
  LibraryCache& operator=(const LibraryCache&) = delete;

  /**
   * Chooses a registered bundle for a module key, preferring the current
   * target. For example, a host bundle wins over a cross-target bundle for a
   * host build.
   * @param moduleKey The module key to find.
   * @return The best matching reader, or nullptr if the key is not registered.
   */
  MoonReader* selectBundle(const std::string& moduleKey) const;

  std::vector<std::unique_ptr<MoonReader>> bundles_;
  // All bundles claiming each module key; target selection happens at lookup
  std::unordered_map<std::string, std::vector<MoonReader*>> moduleToBundle_;
  std::string targetTriple_;  // empty = host
  mutable std::mutex mutex_;
};

}  // namespace sun::moon_bundling
