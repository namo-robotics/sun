#pragma once

/** Defines shared type descriptions used by persistent identities. */
namespace sun::types {
class Type;
}

/** Defines syntax-tree nodes and the annotations used to analyze them. */
namespace sun::ast {
class ExprAST;
}

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "semantic_analysis/declaration_id.h"

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

class PersistentDeclarationId;
class DeclarationRegistry;

/** Structural type identity for independently compiled generic instances. */
class PersistentTypeId {
  std::string encoded_;

 public:
  /** Encode a concrete semantic type at an artifact boundary. */
  static PersistentTypeId fromType(const sun::types::Type& type,
                                   const DeclarationRegistry& table);
  /** Identify a primitive by its stable language spelling. */
  static PersistentTypeId primitive(const std::string& name);
  /** Identify a nominal type without recursively expanding its fields. */
  static PersistentTypeId nominal(const PersistentDeclarationId& declaration);
  /** Identify a mutable or immutable reference to another type. */
  static PersistentTypeId reference(const PersistentTypeId& value,
                                    bool isMutable);
  /** Identify a raw or static pointer to another type. */
  static PersistentTypeId pointer(const PersistentTypeId& value, bool isStatic);
  /** Identify an array by its element type and every dimension. */
  static PersistentTypeId array(const PersistentTypeId& element,
                                const std::vector<uint64_t>& dimensions);
  /** Identify a function signature, including its error and closure behavior.
   */
  static PersistentTypeId function(
      const PersistentTypeId& result,
      const std::vector<PersistentTypeId>& parameters, bool canThrow,
      bool isLambda = false, bool hasRefEnvironment = false,
      bool requiresUnsafe = false, bool isCVariadic = false);

  /** Return the canonical structural encoding. */
  const std::string& encoding() const { return encoded_; }

  /** Compares the stored values for equality. */
  bool operator==(const PersistentTypeId& other) const {
    return encoded_ == other.encoded_;
  }

 private:
  /** Stores an encoded type identity that can cross compilation sessions. */
  explicit PersistentTypeId(std::string encoded)
      : encoded_(std::move(encoded)) {}
};

/** An opaque declaration identifier shared across compiler sessions. */
class PersistentDeclarationId {
  std::string encoded_;

 public:
  /** Construct an unset key for declarations not yet assigned an artifact. */
  PersistentDeclarationId() = default;
  /** Assign original persistent IDs after local declaration collection,
   * excluding imported trees. */
  static void assignOriginals(const sun::ast::ExprAST& root,
                              DeclarationRegistry& table,
                              const std::string& artifactHash);
  /** Read a persistent ID using a local declaration ID; never derive on
   * lookup. */
  static PersistentDeclarationId fromDeclaration(
      DeclarationId id, const DeclarationRegistry& table);
  /** Retain an artifact identifier unchanged; reject an unset identifier. */
  static PersistentDeclarationId fromString(const std::string& value);
  /** Retain an optional artifact identifier, treating an empty string as unset.
   */
  static PersistentDeclarationId fromOptionalString(const std::string& value);
  /** Identify an original declaration in a content-addressed artifact. */
  static PersistentDeclarationId original(const std::string& bundleHash,
                                          uint64_t declarationNumber);
  /** Identify an instance by its template and concrete argument types. */
  static PersistentDeclarationId specialization(
      const PersistentDeclarationId& origin,
      const std::vector<PersistentTypeId>& arguments,
      const std::optional<std::vector<PersistentTypeId>>& variadicArguments =
          std::nullopt);
  /** Identify a declaration cloned within one specific enclosing instance. */
  static PersistentDeclarationId inInstance(
      const PersistentDeclarationId& origin,
      const PersistentDeclarationId& instance);
  /** Identify a generated declaration by a stable role within its origin. */
  static PersistentDeclarationId generated(
      const PersistentDeclarationId& origin, const std::string& role,
      uint64_t slot);

  /** Return the canonical printable identity. */
  const std::string& encoding() const { return encoded_; }

  /** Report whether the persistent identity has been established. */
  bool empty() const { return encoded_.empty(); }

  /** Derive a linker symbol for one explicitly named emission role. */
  std::string symbol(const std::string& role) const;

  /** Compares the stored values for equality. */
  bool operator==(const PersistentDeclarationId& other) const {
    return encoded_ == other.encoded_;
  }

  /** Order opaque identifiers for use in sorted containers. */
  bool operator<(const PersistentDeclarationId& other) const {
    return encoded_ < other.encoded_;
  }

 private:
  /** Stores an encoded declaration identity that can cross compilation
   * sessions. */
  explicit PersistentDeclarationId(std::string encoded)
      : encoded_(std::move(encoded)) {}
};

}  // namespace sun::semantic_analysis
