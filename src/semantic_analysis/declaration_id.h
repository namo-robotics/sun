#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

/** A process-local declaration identity preserved across compiler stages. */
class DeclarationId {
  uint64_t value_ = 0;

 public:
  /** Construct an unassigned local ID. */
  DeclarationId() = default;

  /** Construct a local ID allocated by a declaration table. */
  explicit DeclarationId(uint64_t value) : value_(value) {}

  /** Return the opaque identity value, not a table position or persistent ID.
   */
  uint64_t index() const { return value_; }

  /** Report whether this local ID has been assigned. */
  explicit operator bool() const { return value_ != 0; }

  /** Compares the stored values for equality. */
  bool operator==(DeclarationId other) const { return value_ == other.value_; }

  /** Reports whether the stored values differ. */
  bool operator!=(DeclarationId other) const { return !(*this == other); }

  /** Orders values for use in sorted containers. */
  bool operator<(DeclarationId other) const { return value_ < other.value_; }
};

/** Allocate a unique declaration identity shared by frontend and semantic
 * records. For example, publishing a variable keeps the identity assigned
 * during lookup.
 * @return A nonzero process-local identity that is never reused.
 */
DeclarationId createDeclarationId();

/** Persistent source identities retained across importing analysis sessions.
 */
struct LibraryDeclarationIdentity {
  std::string persistentId;
  std::vector<std::string> parameters;
  std::vector<std::string> typeParameters;
  std::vector<std::string> lifetimeParameters;
};

/** One original declaration exported with its persistent ownership links. */
struct LibraryDeclarationRecord {
  /** Serialized persistent identity of this declaration. */
  std::string persistentId;
  /** Numeric DeclarationKind value identifying the declaration's role. */
  uint32_t kind = 0;
  /** Name of the declaration within its enclosing scope. */
  std::string name;
  /** Persistent identity of the owning declaration, or empty if absent. */
  std::string owner;
  /** Persistent identity of the containing module, or empty if absent. */
  std::string module;
  /** Content hash of the library bundle that owns this declaration. */
  std::string bundleHash;
};

/** Declaration and binder identities owned by one frontend declaration table.
 */
struct DeclarationIdentity {
  std::optional<LibraryDeclarationIdentity> imported;
  DeclarationId id;
  std::weak_ptr<const int> session;
  std::vector<DeclarationId> parameters;
  std::vector<DeclarationId> variadicParameters;
  std::vector<DeclarationId> typeParameters;
  std::vector<DeclarationId> lifetimeParameters;
};

}  // namespace sun::semantic_analysis

/** Hashes local declaration IDs for use as keys in unordered containers. */
template <>
struct std::hash<sun::semantic_analysis::DeclarationId> {
  /** Computes a hash for the supplied value for use in unordered containers. */
  size_t operator()(sun::semantic_analysis::DeclarationId id) const noexcept {
    return std::hash<uint64_t>{}(id.index());
  }
};
