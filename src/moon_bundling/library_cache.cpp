#include "moon_bundling/library_cache.h"

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "abi/abi_compatibility_checker.h"
#include "moon.pb.h"
#include "support/content_hash.h"

/** Builds and loads compiled Moon libraries and their declaration metadata. */
namespace sun::moon_bundling {

LibraryCache& LibraryCache::instance() {
  static LibraryCache cache;
  return cache;
}

void LibraryCache::addBundle(const std::filesystem::path& bundlePath) {
  auto reader = MoonReader::open(bundlePath);
  if (reader) {
    addBundle(std::move(reader));
  }
}

void LibraryCache::addBundle(std::unique_ptr<MoonReader> reader) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto path = std::filesystem::weakly_canonical(reader->getPath());
  std::set<MoonReader*> replaced;
  for (const auto& bundle : bundles_) {
    if (std::filesystem::weakly_canonical(bundle->getPath()) != path) {
      continue;
    }
    if (*bundle->getBytes() == *reader->getBytes()) {
      return;
    }
    replaced.insert(bundle.get());
  }
  for (auto it = moduleToBundle_.begin(); it != moduleToBundle_.end();) {
    std::erase_if(it->second,
                  [&](MoonReader* old) { return replaced.count(old); });
    if (it->second.empty()) {
      it = moduleToBundle_.erase(it);
    } else {
      ++it;
    }
  }
  std::erase_if(bundles_,
                [&](const auto& old) { return replaced.count(old.get()); });
  for (const auto& key : reader->listModules()) {
    moduleToBundle_[key].push_back(reader.get());
  }
  bundles_.push_back(std::move(reader));
}

void LibraryCache::invalidateBundle(const std::filesystem::path& bundlePath) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto path = std::filesystem::weakly_canonical(bundlePath);
  std::set<MoonReader*> replaced;
  for (const auto& bundle : bundles_) {
    if (std::filesystem::weakly_canonical(bundle->getPath()) == path) {
      replaced.insert(bundle.get());
    }
  }
  for (auto it = moduleToBundle_.begin(); it != moduleToBundle_.end();) {
    std::erase_if(it->second,
                  [&](MoonReader* reader) { return replaced.count(reader); });
    if (it->second.empty()) {
      it = moduleToBundle_.erase(it);
    } else {
      ++it;
    }
  }
  std::erase_if(bundles_, [&](const auto& reader) {
    return replaced.count(reader.get());
  });
}

void LibraryCache::setTargetTriple(const std::string& triple,
                                   bool resetChecker) {
  std::lock_guard<std::mutex> lock(mutex_);
  targetTriple_ = triple;
  if (resetChecker) {
    abi::AbiCompatibilityChecker::current().beginCompilation(triple);
  }
}

MoonReader* LibraryCache::selectBundle(const std::string& moduleKey) const {
  const auto it = moduleToBundle_.find(moduleKey);
  if (it == moduleToBundle_.end()) {
    return nullptr;
  }

  llvm::Triple want(targetTriple_.empty() ? llvm::sys::getDefaultTargetTriple()
                                          : targetTriple_);

  // Readers can accumulate across compilations. Prefer the current target's
  // architecture and operating system while retaining registration order on
  // ties.
  MoonReader* best = nullptr;
  int bestScore = -1;
  for (auto* reader : it->second) {
    std::string tripleStr = reader->getTargetTriple();
    int score = 0;
    if (!tripleStr.empty()) {
      llvm::Triple triple(tripleStr);
      bool archMatch = triple.getArch() == want.getArch();
      if (archMatch) {
        score += 1;
      }
      if (archMatch && sameOsFamily(triple, want)) {
        score += 1;
      }
    }
    if (score > bestScore) {
      best = reader;
      bestScore = score;
    }
  }
  return best;
}

MoonReader* LibraryCache::findBundleForModule(const std::string& moduleKey) {
  return selectBundle(moduleKey);
}

std::vector<std::string> LibraryCache::extractNativeArchives(
    const std::set<std::string>& moduleKeys,
    const std::filesystem::path& destDir) {
  std::lock_guard<std::mutex> lock(mutex_);

  std::vector<std::string> extracted;
  std::set<MoonReader*> seenBundles;
  // A bundle carries the archives of the bundles it was built on, so a
  // program linking both a bundle and one built on it meets the same archive
  // twice. The linker would tolerate that, but one copy is enough.
  std::set<std::string> extractedDigests;

  for (const auto& moduleKey : moduleKeys) {
    auto* bundle = findBundleForModule(moduleKey);
    if (!bundle) {
      continue;
    }
    if (bundle->getNativeArchives().empty()) {
      continue;
    }
    if (!seenBundles.insert(bundle).second) {
      continue;  // one visit per bundle
    }

    abi::AbiCompatibilityChecker::current().validate(*bundle, targetTriple_);
    for (const auto& entry : bundle->getNativeArchives()) {
      std::vector<char> data;
      if (!bundle->readNativeArchive(entry, data)) {
        continue;
      }
      const std::string digest =
          sun::support::blake3Hex(llvm::StringRef(data.data(), data.size()));
      if (!extractedDigests.insert(digest).second) {
        continue;
      }
      // Grouped by archive set hash: two versions of one library must not
      // overwrite each other, and the directory name tells the builder and
      // the warnings which symbols an archive carries
      std::error_code ec;
      std::filesystem::path hashDir = destDir / entry.archiveSetHash;
      std::filesystem::create_directories(hashDir, ec);
      if (ec) {
        continue;
      }
      std::filesystem::path out = hashDir / entry.name;
      std::ofstream file(out, std::ios::binary);
      if (!file) {
        continue;
      }
      file.write(data.data(), static_cast<std::streamsize>(data.size()));
      if (!file.good()) {
        continue;
      }
      file.close();
      extracted.push_back(out.string());
    }
  }

  return extracted;
}

bool LibraryCache::hasModule(const std::string& moduleKey) {
  std::lock_guard<std::mutex> lock(mutex_);
  return findBundleForModule(moduleKey) != nullptr;
}

const moon::ModuleMetadata* LibraryCache::getMetadata(
    const std::string& moduleKey) {
  std::lock_guard<std::mutex> lock(mutex_);

  auto* bundle = findBundleForModule(moduleKey);
  if (!bundle) {
    return nullptr;
  }

  abi::AbiCompatibilityChecker::current().validate(*bundle, targetTriple_);
  return bundle->getMetadata(moduleKey);
}

std::unique_ptr<llvm::Module> LibraryCache::loadModule(
    const std::string& moduleKey, llvm::LLVMContext& context) {
  std::lock_guard<std::mutex> lock(mutex_);

  auto* bundle = findBundleForModule(moduleKey);
  if (!bundle) {
    return nullptr;
  }

  abi::AbiCompatibilityChecker::current().validate(*bundle, targetTriple_);
  return bundle->loadModule(moduleKey, context);
}

std::string LibraryCache::getBitcodeId(const std::string& moduleKey) {
  std::lock_guard<std::mutex> lock(mutex_);

  auto* bundle = findBundleForModule(moduleKey);
  if (!bundle) {
    return "";
  }

  return bundle->getBitcodeId(moduleKey);
}

void LibraryCache::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  bundles_.clear();
  moduleToBundle_.clear();
}

}  // namespace sun::moon_bundling
