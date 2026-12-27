/** @file Checks published storage initialization and array ownership transfers.
 */
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "borrow_checker/borrow_checker.h"
#include "borrow_checker/borrow_error.h"
#include "borrow_checker/borrow_state.h"
#include "borrow_checker/loan.h"
#include "intrinsics/intrinsic.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declarations/definition_kind.h"
#include "semantic_analysis/declarations/lifetime_contract.h"
#include "semantic_analysis/declarations/lifetime_kind.h"
#include "semantic_analysis/declarations/records/callable_declaration_record.h"
#include "semantic_analysis/declarations/records/variant_declaration_record.h"
#include "semantic_analysis/program/constant_eval_result.h"
#include "semantic_analysis/program/ids.h"
#include "semantic_analysis/program/nodes/array_query_node.h"
#include "semantic_analysis/program/nodes/assign_node.h"
#include "semantic_analysis/program/nodes/block_node.h"
#include "semantic_analysis/program/nodes/branch_node.h"
#include "semantic_analysis/program/nodes/call_node.h"
#include "semantic_analysis/program/nodes/capture_mode.h"
#include "semantic_analysis/program/nodes/closure_node.h"
#include "semantic_analysis/program/nodes/compare_node.h"
#include "semantic_analysis/program/nodes/construct_node.h"
#include "semantic_analysis/program/nodes/conversion_kind.h"
#include "semantic_analysis/program/nodes/convert_node.h"
#include "semantic_analysis/program/nodes/dereference_node.h"
#include "semantic_analysis/program/nodes/evaluate_node.h"
#include "semantic_analysis/program/nodes/field_node.h"
#include "semantic_analysis/program/nodes/floating_node.h"
#include "semantic_analysis/program/nodes/function_value_node.h"
#include "semantic_analysis/program/nodes/index_node.h"
#include "semantic_analysis/program/nodes/integer_binary_node.h"
#include "semantic_analysis/program/nodes/load_node.h"
#include "semantic_analysis/program/nodes/loop_exit_node.h"
#include "semantic_analysis/program/nodes/loop_node.h"
#include "semantic_analysis/program/nodes/match_node.h"
#include "semantic_analysis/program/nodes/materialize_node.h"
#include "semantic_analysis/program/nodes/pattern_kind.h"
#include "semantic_analysis/program/nodes/raw_memory_node.h"
#include "semantic_analysis/program/nodes/return_node.h"
#include "semantic_analysis/program/nodes/semantic_node_kind.h"
#include "semantic_analysis/program/nodes/storage_node.h"
#include "semantic_analysis/program/nodes/throw_node.h"
#include "semantic_analysis/program/nodes/try_node.h"
#include "semantic_analysis/program/nodes/type_query_node.h"
#include "semantic_analysis/program/nodes/unsafe_node.h"
#include "semantic_analysis/program/nodes/value_category.h"
#include "semantic_analysis/program/semantic_unit.h"
#include "semantic_analysis/program/type.h"
#include "semantic_analysis/program/value_properties.h"
#include "support/error.h"
#include "support/source_location.h"
#include "support/timing/stage_definitions.h"
#include "support/timing/timing_stage.h"

/** Checks ownership without modifying the published semantic unit. */
namespace sun::borrow_checker {
/** Internal storage and loan validation for the public borrow checker. */
namespace {
using namespace semantic_analysis::program;
using sun::semantic_analysis::CallableDeclarationRecord;
using sun::semantic_analysis::ClassDeclarationRecord;
using sun::semantic_analysis::DeclarationKind;
using sun::semantic_analysis::DefinitionKind;
using sun::semantic_analysis::FunctionDeclarationRecord;
using sun::semantic_analysis::LifetimeContract;
using sun::semantic_analysis::LifetimeKind;
using sun::semantic_analysis::VariableDeclarationRecord;
using sun::semantic_analysis::VariantDeclarationRecord;
using support::logAndThrowError;

/** Recognize the resource-free integer types in this increment. */
bool integer(const SemanticUnit& program, TypeId id) {
  const auto& type = program.types().getTypeRecord(id);
  return type.kind == TypeKind::Integer &&
         (type.bitWidth == 8 || type.bitWidth == 16 || type.bitWidth == 32 ||
          type.bitWidth == 64);
}

/** Recognize the supported floating-point precisions. */
bool floating(const SemanticUnit& program, TypeId id) {
  const auto& type = program.types().getTypeRecord(id);
  return type.kind == TypeKind::Float &&
         (type.bitWidth == 32 || type.bitWidth == 64);
}

/** Recognize resource-free values accepted by the current semantic consumers.
 */
bool scalar(const SemanticUnit& program, TypeId id) {
  const auto& type = program.types().getTypeRecord(id);
  if (type.kind == TypeKind::Nominal &&
      program.declarations().getDefinedRecord(type.declaration).getKind() ==
          DeclarationKind::Enum) {
    return std::all_of(nominalMembers(program, type).begin(),
                       nominalMembers(program, type).end(), [&](auto member) {
                         return program.declarations()
                             .getDefinedRecord<VariantDeclarationRecord>(member)
                             .payloadTypes.empty();
                       });
  }
  return integer(program, id) || floating(program, id) ||
         program.types().getTypeRecord(id).kind == TypeKind::Bool ||
         program.types().getTypeRecord(id).kind == TypeKind::Char ||
         program.types().getTypeRecord(id).kind == TypeKind::StaticPointer ||
         program.types().getTypeRecord(id).kind == TypeKind::Pointer ||
         program.types().getTypeRecord(id).kind == TypeKind::NullPointer ||
         program.types().getTypeRecord(id).kind == TypeKind::Function ||
         program.types().getTypeRecord(id).kind == TypeKind::Lambda;
}

/** Recognize inline aggregates with supported ownership and cleanup rules. */
bool ownedAggregate(const SemanticUnit& program, TypeId id) {
  if (isInterfaceValue(program, id)) {
    return true;
  }
  const auto& type = program.types().getTypeRecord(id);
  if (isClassValue(program, id)) {
    return std::all_of(nominalMembers(program, type).begin(),
                       nominalMembers(program, type).end(), [&](auto member) {
                         const auto& field =
                             program.declarations().getDefinedRecord(member);
                         return field.getKind() == DeclarationKind::Function ||
                                (field.getKind() == DeclarationKind::Field &&
                                 (scalar(program, field.getType()) ||
                                  program.types()
                                          .getTypeRecord(field.getType())
                                          .kind == TypeKind::Reference ||
                                  ownedAggregate(program, field.getType())));
                       });
  }
  if (hasEnumPayload(program, id)) {
    return std::all_of(
        nominalMembers(program, type).begin(),
        nominalMembers(program, type).end(), [&](auto member) {
          const auto& variant =
              program.declarations().getDefinedRecord<VariantDeclarationRecord>(
                  member);
          return std::all_of(
              variant.payloadTypes.begin(), variant.payloadTypes.end(),
              [&](auto payload) {
                return scalar(program, payload) ||
                       program.types().getTypeRecord(payload).kind ==
                           TypeKind::Reference ||
                       ownedAggregate(program, payload);
              });
        });
  }
  return type.kind == TypeKind::Array && !type.dimensions.empty() &&
         (scalar(program, type.element) ||
          ownedAggregate(program, type.element));
}

/** Report whether a value carries borrowed storage through references or
 * payloads. For example, Option<ref i32> retains its integer's lifetime after a
 * move.
 * @param program Published declarations and types.
 * @param id Selected value type.
 * @return Whether the value requires reference provenance tracking.
 */
bool containsReferences(const SemanticUnit& program, TypeId id) {
  std::set<size_t> visited;
  std::vector<TypeId> pending{id};
  while (!pending.empty()) {
    const auto current = pending.back();
    pending.pop_back();
    if (!visited.insert(current.index()).second) {
      continue;
    }
    const auto& type = program.types().getTypeRecord(current);
    if (type.kind == TypeKind::Reference || type.kind == TypeKind::Lambda ||
        isInterfaceValue(program, current)) {
      return true;
    }
    if (type.kind == TypeKind::Array) {
      pending.push_back(type.element);
    }
    if (isClassValue(program, current)) {
      const auto& declaration =
          program.declarations().getDefinedRecord(type.declaration);
      if (declaration.getSpecialization()) {
        const auto& arguments = declaration.getSpecialization()->arguments;
        pending.insert(pending.end(), arguments.begin(), arguments.end());
      }
      for (auto member : nominalMembers(program, type)) {
        const auto& field = program.declarations().getDefinedRecord(member);
        if (field.getKind() == DeclarationKind::Field) {
          pending.push_back(field.getType());
        }
      }
    }
    if (hasEnumPayload(program, current)) {
      for (auto member : nominalMembers(program, type)) {
        const auto& payloads =
            program.declarations()
                .getDefinedRecord<VariantDeclarationRecord>(member)
                .payloadTypes;
        pending.insert(pending.end(), payloads.begin(), payloads.end());
      }
    }
  }
  return false;
}

/** Recognize scalar storage and fixed or unsized arrays of scalar elements. */
bool borrowable(const SemanticUnit& program, TypeId id) {
  const auto& type = program.types().getTypeRecord(id);
  return scalar(program, id) || ownedAggregate(program, id) ||
         isInterfaceValue(program, id) ||
         (type.kind == TypeKind::Array &&
          (scalar(program, type.element) ||
           ownedAggregate(program, type.element)));
}

/** Return the selected scalar representation width for conversion validation.
 */
unsigned scalarWidth(const SemanticUnit& program, TypeId id) {
  const auto& type = program.types().getTypeRecord(id);
  return type.kind == TypeKind::Bool   ? 1
         : type.kind == TypeKind::Char ? 32
                                       : type.bitWidth;
}

/** Recognize storage whose lifetime spans the program rather than a function.
 */
bool globalVariable(const SemanticUnit& program, DeclarationId id) {
  const auto& declaration = program.declarations().getDefinedRecord(id);
  return declaration.getKind() == DeclarationKind::Variable &&
         (!declaration.owner || program.declarations()
                                        .getDefinedRecord(declaration.owner)
                                        .getKind() == DeclarationKind::Module);
}

/** Select borrow-checker storage using the published declaration ownership
 * index. For example, a function combines its own storage with captured storage
 * and globals. Only the global selection is retained here; mutable checking
 * state belongs to each checker.
 */
struct BorrowStorageSelection {
  const semantic_analysis::DeclarationRegistry& declarations;
  std::vector<size_t> globalPositions;

  /** Collect global storage positions once for this borrow-checking invocation.
   */
  explicit BorrowStorageSelection(const SemanticUnit& program)
      : declarations(program.declarations()) {
    support::TimingStage setupTiming(support::timing_stages::BorrowCheckSetup);
    const auto& ids = declarations.ids();
    for (size_t position = 0; position < ids.size(); ++position) {
      if (globalVariable(program, ids[position])) {
        globalPositions.push_back(position);
      }
    }
  }

  /** Select owned, captured, and global storage in original table order.
   * @param function Current callable, or an absent local ID for an initializer
   * or assertion.
   * @return Unique table positions of storage relevant to this checker.
   */
  std::vector<size_t> selectStoragePositions(DeclarationId function) const {
    auto positions = globalPositions;
    /** Add storage declarations while excluding nested callables and type
     * declarations. */
    const auto addStorage = [&](DeclarationId id) {
      const auto& declaration = declarations.getDefinedRecord(id);
      const auto kind = declaration.getKind();
      if (kind == DeclarationKind::Parameter && declaration.owner) {
        const auto* owner = dynamic_cast<const CallableDeclarationRecord*>(
            &declarations.getDefinedRecord(declaration.owner));
        if (owner && owner->variadicParameter == id) {
          return;
        }
      }
      if (kind == DeclarationKind::Variable ||
          kind == DeclarationKind::Parameter ||
          kind == DeclarationKind::Binding) {
        positions.push_back(declarations.allocationPosition(id));
      }
    };
    for (auto id : declarations.ownedBy(function)) {
      addStorage(id);
    }
    if (function) {
      for (const auto& capture :
           declarations.getDefinedRecord<CallableDeclarationRecord>(function)
               .captures) {
        addStorage(capture.declaration);
      }
    }
    std::sort(positions.begin(), positions.end());
    positions.erase(std::unique(positions.begin(), positions.end()),
                    positions.end());
    return positions;
  }
};

/** Check a semantic function body with fresh storage state.
 * For example, reject a local read before initialization. Each callable has
 * independent loan state; calls do not traverse callees.
 */
class SemanticUnitChecker {
  const SemanticUnit& program;
  DeclarationId function;
  TypeId result;
  unsigned unsafeDepth = 0;
  /** Direct argument conversions selected by the established callable contract.
   */
  std::set<size_t> rawPointerArguments;
  /** Result views authorized directly by the current const method return. */
  std::set<size_t> methodReturnViews;
  std::set<size_t> evaluatedValues;
  std::set<size_t> initialized;
  std::map<size_t, SemanticNodeId> moves;

  /** A possible storage source and the loan through which it is accessed.
   * Conditional references retain every possible source until scope exit.
   */
  struct StorageOrigin {
    DeclarationId declaration;
    DeclarationId loan;
    SemanticNodeId temporary;
    /** Scope-only provenance retained by an unsafe conversion of a named
     * pointer. */
    DeclarationId lifetimeAnchor;
    /** A reference carried by a parameter points outside the parameter's own
     * storage. */
    bool carried = false;
    /** Preserve whether a retained reference grants mutable access. */
    bool mutableBorrow = false;
    /** Access is through a payload binding rather than the matched owner. */
    bool payloadBorrow = false;
    /** Field identities projected from the owning declaration, from outermost
     * inward. */
    std::vector<size_t> fieldPath;
    /** A dereference lends storage rather than transferring its owner. */
    bool referenceAccess = false;
    /** Holder whose retained reference authorizes access to this referent. */
    DeclarationId accessOwner;
    /** Compare origins when joining selected storage paths. */
    bool operator==(const StorageOrigin&) const = default;
  };

  /** Possible sources of one checked storage operation. */
  using StorageOrigins = std::vector<StorageOrigin>;

  /** Initialization keys for fields share the existing control-flow state sets.
   */
  struct FieldStorage {
    DeclarationId root;
    std::vector<size_t> path;
    TypeId type;
    std::string name;
  };

  std::map<size_t, FieldStorage> fieldStorage;
  std::map<std::pair<size_t, std::vector<size_t>>, size_t> fieldKeys;
  size_t nextFieldKey = 0;

  /** Reserve stable field keys before checking branches or loops.
   * For example, holder.first and holder.second receive independent keys.
   * @param root Owning variable, parameter or pattern binding.
   * @param type Class type at the current projection.
   * @param path Field identities already projected from the root.
   * @param name Diagnostic spelling of the current projection.
   */
  void collectFieldStorage(DeclarationId root, TypeId type,
                           std::vector<size_t> path, const std::string& name) {
    if (!isClassValue(program, type)) {
      return;
    }
    for (auto member :
         nominalMembers(program, program.types().getTypeRecord(type))) {
      const auto& field = program.declarations().getDefinedRecord(member);
      if (field.getKind() != DeclarationKind::Field) {
        continue;
      }
      auto selected = path;
      selected.push_back(member.index());
      const auto key = ++nextFieldKey;
      const auto label = name + "." + field.name;
      fieldKeys.emplace(std::make_pair(root.index(), selected), key);
      fieldStorage.emplace(
          key, FieldStorage{root, selected, field.getType(), label});
      collectFieldStorage(root, field.getType(), selected, label);
    }
  }

  /** Return the initialization key of a selected owning storage path. */
  size_t storageKey(const StorageOrigin& origin) const {
    if (!origin.declaration) {
      return 0;
    }
    return origin.fieldPath.empty()
               ? origin.declaration.index()
               : fieldKeys.at({origin.declaration.index(), origin.fieldPath});
  }

  /** Test whether a field belongs to a selected owner or projected subobject.
   */
  bool below(const FieldStorage& field, const StorageOrigin& origin) const {
    return field.root == origin.declaration &&
           field.path.size() >= origin.fieldPath.size() &&
           std::equal(origin.fieldPath.begin(), origin.fieldPath.end(),
                      field.path.begin());
  }

  /** Restore a written owner and every field contained in its new value. */
  void initializeStorage(const StorageOrigin& origin) {
    if (!origin.declaration) {
      return;
    }
    const auto key = storageKey(origin);
    initialized.insert(key);
    moves.erase(key);
    for (const auto& [fieldKey, field] : fieldStorage) {
      if (below(field, origin)) {
        initialized.insert(fieldKey);
        moves.erase(fieldKey);
      }
    }
  }

  std::map<size_t, StorageOrigins> boundStorage;
  BorrowState loans;
  size_t scopeDepth = 0;
  /** Closure loans created while evaluating arguments initially last through
   * that call. */
  size_t argumentDepth = 0;
  /** Temporary capture loans owned by each nested call under evaluation. */
  std::vector<std::set<size_t>> temporaryCaptureLoans;
  std::map<size_t, size_t> localScopes;
  std::set<size_t> expiredStorage;
  std::map<size_t, StorageOrigins> referenceTargets;
  /** Borrowed storage retained inside an aggregate, including earlier
   * assignments. */
  std::map<size_t, StorageOrigins> aggregateTargets;

  /** Lifetime contract and optional receiver retained by a callable value. */
  struct CallableLifetimeContract {
    const LifetimeContract* lifetimes;
    DeclarationId receiver;

    /** Compare canonical contract references when merging possible targets. */
    bool operator==(const CallableLifetimeContract&) const = default;
  };

  /** Possible callable contracts retained by local lambda storage. */
  std::map<size_t, std::vector<CallableLifetimeContract>> callableTargets;
  /** Source declarations whose storage is supplied by this callable's
   * environment. */
  std::set<size_t> capturedStorage;
  /** Borrow permissions for environment slots that alias a source value
   * directly. */
  std::map<size_t, bool> capturedBorrows;
  std::map<size_t, size_t> storageOrder;
  size_t nextStorageOrder = 0;
  std::map<size_t, StorageOrigins> borrowedStorage;
  std::map<size_t, StorageOrigins> selectedStorage;
  std::set<size_t> callBorrows;
  /** Named enum storage cannot move or change while its payloads are matched.
   */
  std::set<size_t> matchedStorage;
  std::map<size_t, StorageOrigins> borrowedPayloadStorage;

  /** Expire local storage and loans after checking one lexical scope. */
  void leaveScope() {
    for (auto it = localScopes.begin(); it != localScopes.end();) {
      if (it->second == scopeDepth) {
        expiredStorage.insert(it->first);
        it = localScopes.erase(it);
      } else {
        ++it;
      }
    }
    loans.exitScope(scopeDepth);
    --scopeDepth;
  }

  /** Report whether a value retains storage, including opaque callback handles.
   */
  bool carriesReferences(SemanticNodeId id) const {
    if (!id) {
      return false;
    }
    const auto found = borrowedStorage.find(id.index());
    return containsReferences(program, program.tree().node(id).type) ||
           (found != borrowedStorage.end() && !found->second.empty());
  }

  /** Prevent a callee from moving a handle beyond its captured frame. */
  void requireTransferableEnvironment(SemanticNodeId argument,
                                      SemanticNodeId operation) const {
    if (!ownedAggregate(program, program.tree().node(argument).type) ||
        !carriesReferences(argument)) {
      return;
    }
    for (const auto& origin : borrowedStorage.at(argument.index())) {
      if (origin.lifetimeAnchor &&
          localScopes.contains(origin.lifetimeAnchor.index())) {
        throw buildBorrowCheckError(
            {{"cannot pass a value holding this frame's captured environment "
              "by value",
              position(operation),
              {}}});
      }
    }
  }

  /** Keep frame lifetime bounds when a result hides its callback
   * representation. */
  void retainFrameOrigins(StorageOrigins& origins) const {
    std::erase_if(origins,
                  [](const auto& origin) { return !origin.lifetimeAnchor; });
  }

  /** Reject references to storage whose declaring block has ended. */
  void requireLiveStorage(const StorageOrigins& origins,
                          SemanticNodeId id) const {
    for (const auto& origin : origins) {
      if ((origin.declaration &&
           expiredStorage.contains(origin.declaration.index())) ||
          (origin.lifetimeAnchor &&
           expiredStorage.contains(origin.lifetimeAnchor.index()))) {
        throw buildBorrowCheckError(
            {{"Reference outlives its local storage", position(id), {}}});
      }
    }
  }

  /** Retain only loans that still exist after a result leaves a nested scope.
   */
  void refreshLoans(StorageOrigins& origins) const {
    for (auto& origin : origins) {
      if (origin.loan &&
          program.declarations().getDefinedRecord(origin.loan).getKind() !=
              DeclarationKind::Parameter &&
          !loans.isActiveRef(loanKey(origin.loan))) {
        origin.loan = {};
      }
    }
  }

  /** Map a source operation to the existing diagnostic position format. */
  support::SourceLocation position(SemanticNodeId id) const {
    const auto& span = program.source(program.tree().node(id).origin.syntax);
    return span;
  }

  /** Keep loan identities distinct when nested scopes reuse a source name. */
  std::string loanKey(DeclarationId id) const {
    return std::to_string(id.index());
  }

  /** Report existing loan diagnostics using source names rather than IDs. */
  void requireLoan(const BorrowCheckResult& result, SemanticNodeId id) const {
    if (result.allowed) {
      return;
    }
    auto message = result.errorMessage;
    if (!result.conflictingLoan.borrowedVar.empty() &&
        result.conflictingLoan.borrowedVar == result.conflictingLoan.refName) {
      message += "; an owner retains its storage";
    }
    for (auto declaration : program.declarations().ids()) {
      const auto key = "'" + loanKey(declaration) + "'";
      const auto name =
          "'" + program.declarations().getDefinedRecord(declaration).name + "'";
      size_t offset = 0;
      while ((offset = message.find(key, offset)) != std::string::npos) {
        message.replace(offset, key.size(), name);
        offset += name.size();
      }
    }
    throw buildBorrowCheckError(
        {{message, position(id), {result.conflictingLoan.location}}});
  }

  /** Keep a reference loan alive for the scope retaining its aggregate value.
   * For example, Holder.Of(value) prevents value from moving while held.
   * @param origins Referents and their existing access loans.
   * @param depth Scope which will retain the references.
   * @param operation Source operation used for diagnostics.
   */
  void retainOrigins(StorageOrigins& origins, size_t depth,
                     SemanticNodeId operation) {
    for (auto& origin : origins) {
      if (!origin.declaration || origin.carried) {
        continue;
      }
      if (!origin.loan) {
        requireLoan(
            loans.addBorrow(
                loanKey(origin.declaration), loanKey(origin.declaration),
                origin.mutableBorrow ? BorrowKind::Mutable : BorrowKind::Shared,
                depth, position(operation)),
            operation);
        origin.loan = origin.declaration;
      }
      loans.retainBorrows(loanKey(origin.declaration), depth);
      for (auto& pending : temporaryCaptureLoans) {
        pending.erase(origin.loan.index());
      }
    }
  }

  /** Release only temporary captures belonging to the completed call. */
  void finishCallLoans() {
    for (auto loan : temporaryCaptureLoans.back()) {
      loans.releaseBorrow(std::to_string(loan));
    }
    temporaryCaptureLoans.pop_back();
  }

  /** Keep owned captures initialized for the closure's next invocation. */
  void requireRestoredCaptures(SemanticNodeId operation) const {
    if (!function) {
      return;
    }
    const auto& callable =
        program.declarations().getDefinedRecord<CallableDeclarationRecord>(
            function);
    for (const auto& capture : callable.captures) {
      if (ownedAggregate(program, capture.type)) {
        requireInitialized(StorageOrigins{{capture.declaration, {}}},
                           operation);
      }
    }
  }

  /** Find the published contracts selected by an indirect callable value. */
  std::vector<CallableLifetimeContract> callableContracts(
      SemanticNodeId id) const {
    const auto& node = program.tree().node(id);
    if (const auto* closure = dynamic_cast<const ClosureNode*>(&node)) {
      const auto& callable =
          program.declarations().getDefinedRecord<CallableDeclarationRecord>(
              closure->function);
      return {{&callable.lifetimes, callable.receiver}};
    }
    if (const auto* evaluation = dynamic_cast<const EvaluateNode*>(&node)) {
      return callableContracts(evaluation->result);
    }
    if (const auto* conversion = dynamic_cast<const ConvertNode*>(&node)) {
      return callableContracts(conversion->value);
    }
    if (const auto* load = dynamic_cast<const LoadNode*>(&node)) {
      if (const auto* storage = dynamic_cast<const StorageNode*>(
              &program.tree().node(load->storage))) {
        if (auto found = callableTargets.find(storage->declaration.index());
            found != callableTargets.end()) {
          return found->second;
        }
        return {{&program.declarations()
                      .getDefinedRecord(storage->declaration)
                      .getLifetimes(),
                 {}}};
      }
    }
    return {};
  }

  /** Decide whether an origin refers to storage supplied by the caller. */
  bool externalStorage(const StorageOrigin& origin) const {
    if (!origin.declaration) {
      return false;
    }
    const auto& declaration =
        program.declarations().getDefinedRecord(origin.declaration);
    return declaration.getKind() == DeclarationKind::Parameter &&
           (origin.carried ||
            program.types().getTypeRecord(declaration.getType()).kind ==
                TypeKind::Reference);
  }

  /** Require a captured environment to outlive storage a callee may update. */
  void requireEnvironmentOutlives(const StorageOrigin& source,
                                  const StorageOrigin& target,
                                  SemanticNodeId operation,
                                  bool initializing = false) const {
    const auto anchor =
        source.lifetimeAnchor ? source.lifetimeAnchor : source.declaration;
    if (!anchor && !source.temporary) {
      return;
    }
    if (source.declaration && globalVariable(program, source.declaration)) {
      return;
    }
    bool allowed = !source.temporary;
    const bool externalSource =
        externalStorage(source) && !source.lifetimeAnchor;
    const bool externalTarget = externalStorage(target);
    if (allowed && externalTarget) {
      allowed = externalSource;
      if (allowed) {
        const auto& from =
            program.declarations().getDefinedRecord(source.declaration);
        const auto& to =
            program.declarations().getDefinedRecord(target.declaration);
        const auto first = from.getLifetimes().lifetime;
        const auto second = to.getLifetimes().lifetime;
        allowed = initializing || source.declaration == target.declaration ||
                  first.kind == LifetimeKind::Static ||
                  (first.kind == LifetimeKind::Parameter &&
                   second.kind == LifetimeKind::Parameter &&
                   first.parameter == second.parameter) ||
                  (to.name == "this" && first.kind == LifetimeKind::Receiver);
        if (!allowed) {
          for (const auto& bound : to.getLifetimes().arguments) {
            allowed |=
                (from.name == "this" && bound.kind == LifetimeKind::Receiver) ||
                (first.kind == LifetimeKind::Parameter &&
                 bound.kind == LifetimeKind::Parameter &&
                 first.parameter == bound.parameter);
          }
        }
        if (!allowed && to.name == "this" &&
            first.kind == LifetimeKind::Parameter) {
          const auto& binder =
              program.declarations().getDefinedRecord(first.parameter);
          allowed =
              program.declarations().getDefinedRecord(binder.owner).getKind() ==
                  DeclarationKind::Class &&
              program.declarations().getDefinedRecord(to.owner).owner ==
                  binder.owner;
        }
      }
    } else if (allowed && !externalSource && target.declaration) {
      const auto sourceDepth = localScopes.contains(anchor.index())
                                   ? localScopes.at(anchor.index())
                                   : 0;
      const auto targetDepth = localScopes.contains(target.declaration.index())
                                   ? localScopes.at(target.declaration.index())
                                   : 0;
      allowed = !globalVariable(program, target.declaration) &&
                sourceDepth <= targetDepth;
    }
    if (!allowed) {
      throw buildBorrowCheckError(
          {{"captured environment does not outlive its destination",
            position(operation),
            {}}});
    }
  }

  /** Enforce relationships between callback and destination positions at a
   * call. */
  void checkEnvironmentArguments(const CallNode& call,
                                 const CallableLifetimeContract& callable,
                                 SemanticNodeId operation) {
    const auto& contract = *callable.lifetimes;
    const auto receiver = callable.receiver;
    const auto& signature = program.types().getTypeRecord(call.signature);
    const size_t receiverArgumentCount = signature.receiver ? 1 : 0;
    if (contract.parameters.size() + receiverArgumentCount !=
        call.arguments.size()) {
      return;
    }
    /** Match lifetime metadata to operands without putting the receiver in the
     * explicit parameter contract. */
    const auto getArgumentLifetimes =
        [&](size_t index) -> const LifetimeContract& {
      if (receiverArgumentCount && index == 0) {
        return program.declarations().getDefinedRecord(receiver).getLifetimes();
      }
      return contract.parameters.at(index - receiverArgumentCount);
    };
    for (size_t source = 0; source < call.arguments.size(); ++source) {
      if (program.types()
              .getTypeRecord(signature.getCallOperandType(source))
              .kind != TypeKind::Lambda) {
        continue;
      }
      const auto life = getArgumentLifetimes(source).lifetime;
      if (receiver && call.callable &&
          (life.kind == LifetimeKind::Receiver ||
           (life.kind == LifetimeKind::Parameter &&
            program.declarations()
                    .getDefinedRecord(program.declarations()
                                          .getDefinedRecord(life.parameter)
                                          .owner)
                    .getKind() == DeclarationKind::Class))) {
        const auto& origins =
            borrowedStorage.at(call.arguments[source].index());
        const auto& receivers = borrowedStorage.at(call.callable.index());
        for (const auto& origin : origins) {
          for (const auto& receiver : receivers) {
            requireEnvironmentOutlives(origin, receiver, operation);
          }
        }
        for (const auto& receiver : receivers) {
          if (!receiver.declaration) {
            continue;
          }
          auto stored = origins;
          retainOrigins(stored,
                        localScopes.contains(receiver.declaration.index())
                            ? localScopes.at(receiver.declaration.index())
                            : scopeDepth,
                        operation);
          auto& retained = aggregateTargets[receiver.declaration.index()];
          for (const auto& origin : stored) {
            if (std::find(retained.begin(), retained.end(), origin) ==
                retained.end()) {
              retained.push_back(origin);
            }
          }
        }
      }
      for (size_t target = 0; target < call.arguments.size(); ++target) {
        if (program.types()
                .getTypeRecord(signature.getCallOperandType(target))
                .kind != TypeKind::Reference) {
          continue;
        }
        const auto destination = getArgumentLifetimes(target).lifetime;
        bool related = life.kind == LifetimeKind::Receiver && target == 0 &&
                       receiverArgumentCount;
        related |= life.kind == LifetimeKind::Parameter &&
                   destination.kind == LifetimeKind::Parameter &&
                   life.parameter == destination.parameter;
        if (life.kind == LifetimeKind::Parameter) {
          const auto& binder =
              program.declarations().getDefinedRecord(life.parameter);
          related |=
              target == 0 && receiverArgumentCount &&
              program.declarations().getDefinedRecord(binder.owner).getKind() ==
                  DeclarationKind::Class;
          for (const auto& argument : getArgumentLifetimes(target).arguments) {
            related |= argument.kind == LifetimeKind::Parameter &&
                       argument.parameter == life.parameter;
          }
        }
        if (!related) {
          continue;
        }
        const auto& origins =
            borrowedStorage.at(call.arguments[source].index());
        const auto& destinations =
            borrowedStorage.at(call.arguments[target].index());
        for (const auto& origin : origins) {
          for (const auto& destination : destinations) {
            requireEnvironmentOutlives(origin, destination, operation);
          }
        }
        for (const auto& destination : destinations) {
          if (!destination.declaration) {
            continue;
          }
          auto stored = origins;
          retainOrigins(stored,
                        localScopes.contains(destination.declaration.index())
                            ? localScopes.at(destination.declaration.index())
                            : scopeDepth,
                        operation);
          auto& retained = aggregateTargets[destination.declaration.index()];
          for (const auto& origin : stored) {
            if (std::find(retained.begin(), retained.end(), origin) ==
                retained.end()) {
              retained.push_back(origin);
            }
          }
        }
      }
    }
    for (size_t target = 0; target < call.arguments.size(); ++target) {
      if (program.types()
              .getTypeRecord(signature.getCallOperandType(target))
              .kind != TypeKind::Reference) {
        continue;
      }
      for (const auto& binding : getArgumentLifetimes(target).arguments) {
        for (size_t source = 0; source < call.arguments.size(); ++source) {
          const auto life = getArgumentLifetimes(source).lifetime;
          const bool related = (binding.kind == LifetimeKind::Receiver &&
                                receiverArgumentCount && source == 0) ||
                               (binding.kind == LifetimeKind::Parameter &&
                                life.kind == LifetimeKind::Parameter &&
                                binding.parameter == life.parameter);
          if (!related || source == target ||
              !borrowedStorage.contains(call.arguments[source].index())) {
            continue;
          }
          const auto sources =
              borrowedStorage.at(call.arguments[source].index());
          const auto destinations =
              borrowedStorage.at(call.arguments[target].index());
          for (const auto& destination : destinations) {
            for (const auto& origin : sources) {
              requireEnvironmentOutlives(origin, destination, operation);
            }
            if (destination.declaration) {
              auto stored = sources;
              retainOrigins(
                  stored,
                  localScopes.contains(destination.declaration.index())
                      ? localScopes.at(destination.declaration.index())
                      : scopeDepth,
                  operation);
              auto& retained =
                  aggregateTargets[destination.declaration.index()];
              for (const auto& origin : stored) {
                if (std::find(retained.begin(), retained.end(), origin) ==
                    retained.end()) {
                  retained.push_back(origin);
                }
              }
            }
          }
        }
      }
    }
    // A mutating call may retain references carried by its value arguments.
    // Their owners must outlive the destination, including reverse destruction
    // order for declarations in the same scope.
    for (size_t target = 0; target < call.arguments.size(); ++target) {
      const auto& parameter =
          program.types().getTypeRecord(signature.getCallOperandType(target));
      if (parameter.kind != TypeKind::Reference || !parameter.isMutable) {
        continue;
      }
      const auto destinations =
          borrowedStorage.at(call.arguments[target].index());
      for (size_t source = 0; source < call.arguments.size(); ++source) {
        if (source == target ||
            program.types()
                    .getTypeRecord(signature.getCallOperandType(source))
                    .kind == TypeKind::Reference ||
            program.types()
                    .getTypeRecord(signature.getCallOperandType(source))
                    .kind == TypeKind::Lambda ||
            !carriesReferences(call.arguments[source])) {
          continue;
        }
        const auto origins = borrowedStorage.at(call.arguments[source].index());
        for (const auto& destination : destinations) {
          if (!destination.declaration) {
            continue;
          }
          const auto owner = destination.declaration.index();
          for (const auto& origin : origins) {
            if (origin.carried || !origin.declaration ||
                globalVariable(program, origin.declaration)) {
              continue;
            }
            const auto borrowed = origin.declaration.index();
            const auto sourceDepth =
                localScopes.contains(borrowed) ? localScopes.at(borrowed) : 0;
            const auto targetDepth =
                localScopes.contains(owner) ? localScopes.at(owner) : 0;
            if (sourceDepth > targetDepth ||
                (sourceDepth == targetDepth &&
                 storageOrder.contains(borrowed) &&
                 storageOrder.contains(owner) &&
                 storageOrder.at(borrowed) > storageOrder.at(owner))) {
              throw buildBorrowCheckError(
                  {{"cannot retain borrowed storage beyond the lifetime of its "
                    "owner",
                    position(operation),
                    {}}});
            }
          }
          auto stored = origins;
          retainOrigins(
              stored,
              localScopes.contains(owner) ? localScopes.at(owner) : scopeDepth,
              operation);
          auto& retained = aggregateTargets[owner];
          for (const auto& origin : stored) {
            if (std::find(retained.begin(), retained.end(), origin) ==
                retained.end()) {
              retained.push_back(origin);
            }
          }
        }
      }
    }
  }

  /** Reject invalidation of storage whose enum payloads are being matched. */
  void requireUnmatchedStorage(DeclarationId declaration,
                               SemanticNodeId operation) const {
    if (declaration && matchedStorage.contains(declaration.index())) {
      logAndThrowError(
          "cannot move '" +
              program.declarations().getDefinedRecord(declaration).name +
              "' while it is being matched — its payloads are "
              "borrowed by the match arms",
          position(operation));
    }
  }

  /** Check write access through every possible reference selected by a place.
   */
  void requireMutableStorage(SemanticNodeId id) const {
    const auto& node = program.tree().node(id);
    if (const auto* storage = dynamic_cast<const StorageNode*>(&node)) {
      const auto capture = capturedBorrows.find(storage->declaration.index());
      if (capture != capturedBorrows.end() && !capture->second) {
        logAndThrowError("Cannot mutate a shared captured borrow",
                         position(id));
      }
    }
    if (const auto* field = dynamic_cast<const FieldNode*>(&node)) {
      requireMutableStorage(field->base);
    } else if (const auto* index = dynamic_cast<const IndexNode*>(&node)) {
      requireMutableStorage(index->base);
    } else if (const auto* block = dynamic_cast<const BlockNode*>(&node)) {
      requireMutableStorage(block->operations.back());
    } else if (const auto* branch = dynamic_cast<const BranchNode*>(&node)) {
      requireMutableStorage(branch->thenBlock);
      requireMutableStorage(branch->elseBlock);
    } else if (const auto* unsafe = dynamic_cast<const UnsafeNode*>(&node)) {
      requireMutableStorage(unsafe->body);
    } else if (const auto* dereference =
                   dynamic_cast<const DereferenceNode*>(&node)) {
      if (!program.types()
               .getTypeRecord(program.tree().node(dereference->reference).type)
               .isMutable) {
        logAndThrowError("Cannot write through a shared reference",
                         position(id));
      }
    }
  }

  /** Require all possible selected sources to remain initialized. */
  void requireInitialized(const StorageOrigins& origins,
                          SemanticNodeId operation) const {
    for (const auto& origin : origins) {
      if (origin.carried || !origin.declaration) {
        continue;
      }
      requireInitialized(origin.declaration, operation);
      const auto key = storageKey(origin);
      if (!initialized.contains(key)) {
        throw buildBorrowCheckError(
            {{"use of moved field '" + fieldStorage.at(key).name + "'",
              position(operation),
              {}}});
      }
      for (const auto& [fieldKey, field] : fieldStorage) {
        if (below(field, origin) && !initialized.contains(fieldKey)) {
          throw buildBorrowCheckError(
              {{"cannot use '" +
                    program.declarations()
                        .getDefinedRecord(origin.declaration)
                        .name +
                    "' as a whole: its field '" + field.name +
                    "' was moved out",
                position(operation),
                {}}});
        }
      }
    }
  }

  /** Identify a whole array that may be transferred, including a selection. */
  bool wholeArrayStorage(SemanticNodeId id) const {
    const auto& node = program.tree().node(id);
    if (node.kind() == SemanticNodeKind::Storage ||
        node.kind() == SemanticNodeKind::Materialize ||
        node.kind() == SemanticNodeKind::Dereference) {
      return true;
    }
    if (const auto* field = dynamic_cast<const FieldNode*>(&node)) {
      return wholeArrayStorage(field->base);
    }
    if (const auto* block = dynamic_cast<const BlockNode*>(&node)) {
      return !block->operations.empty() &&
             wholeArrayStorage(block->operations.back());
    }
    if (const auto* branch = dynamic_cast<const BranchNode*>(&node)) {
      return branch->elseBlock && wholeArrayStorage(branch->thenBlock) &&
             wholeArrayStorage(branch->elseBlock);
    }
    if (const auto* unsafe = dynamic_cast<const UnsafeNode*>(&node)) {
      return wholeArrayStorage(unsafe->body);
    }
    return false;
  }

  /** Collect storage states on edges leaving the current loop body. */
  struct LoopState {
    SemanticNodeId id;
    std::vector<std::set<size_t>> breaks;
    std::vector<std::set<size_t>> continues;
  };

  std::vector<LoopState> loops;
  /** Ownership states on exceptional edges into each active protected block. */
  std::vector<std::vector<std::set<size_t>>> exceptionalStates;
  /** Catch payloads available to bare rethrows, including anonymous handlers.
   */
  std::vector<DeclarationId> caughtBindings;
  bool reachable = true;

  /** Record ownership at a possible transfer to an enclosing handler. */
  void recordExceptionalEdge() {
    if (!reachable) {
      return;
    }
    for (auto& states : exceptionalStates) {
      states.push_back(initialized);
    }
  }

  std::set<size_t>& visited;

  /** Report a source read whose storage is absent on a reachable path. */
  void requireInitialized(DeclarationId declaration,
                          SemanticNodeId operation) const {
    if (!declaration || initialized.contains(declaration.index())) {
      return;
    }
    const auto& record = program.declarations().getDefinedRecord(declaration);
    const auto& span =
        program.source(program.tree().node(operation).origin.syntax);
    const auto& location = span;
    if (ownedAggregate(program, record.getType())) {
      throw buildBorrowCheckError(
          {{"use of moved variable '" + record.name + "'", location, {}}});
    }
    logAndThrowError("Cannot read scalar storage before initialization",
                     location);
  }

  /** Resolve named storage or a fresh array temporary in evaluation order.
   * For example, indexing a returned array has no named root declaration.
   * @param id Checked storage projection to visit.
   * @return Possible owning declarations and access loans; empty for a
   * temporary.
   */
  StorageOrigins storage(SemanticNodeId id) {
    if (auto bound = boundStorage.find(id.index());
        bound != boundStorage.end()) {
      return bound->second;
    }
    if (const auto* block =
            dynamic_cast<const BlockNode*>(&program.tree().node(id))) {
      visited.insert(id.index());
      if (block->operations.empty() ||
          block->category != ValueCategory::Storage) {
        logAndThrowError("Storage block requires a final storage operation");
      }
      ++scopeDepth;
      for (size_t i = 0; i + 1 < block->operations.size(); ++i) {
        check(block->operations[i]);
      }
      auto origins = storage(block->operations.back());
      leaveScope();
      refreshLoans(origins);
      return origins;
    }
    if (const auto* branch =
            dynamic_cast<const BranchNode*>(&program.tree().node(id))) {
      visited.insert(id.index());
      check(branch->condition);
      const auto before = initialized;
      auto origins = storage(branch->thenBlock);
      const auto afterThen = initialized;
      initialized = before;
      const auto alternative = storage(branch->elseBlock);
      initialized = join({afterThen, initialized});
      for (const auto& origin : alternative) {
        if (std::find(origins.begin(), origins.end(), origin) ==
            origins.end()) {
          origins.push_back(origin);
        }
      }
      requireInitialized(origins, id);
      return origins;
    }
    if (const auto* unsafe =
            dynamic_cast<const UnsafeNode*>(&program.tree().node(id))) {
      visited.insert(id.index());
      ++unsafeDepth;
      auto origins = storage(unsafe->body);
      --unsafeDepth;
      return origins;
    }
    if (const auto* field =
            dynamic_cast<const FieldNode*>(&program.tree().node(id))) {
      visited.insert(id.index());
      auto origins = storage(field->base);
      for (auto& origin : origins) {
        if (origin.declaration && !origin.carried) {
          requireInitialized(origin.declaration, id);
          const auto key = storageKey(origin);
          if (!initialized.contains(key)) {
            throw buildBorrowCheckError(
                {{"use of moved field '" + fieldStorage.at(key).name + "'",
                  position(id),
                  {}}});
          }
        }
        auto path = origin.fieldPath;
        path.push_back(field->field.index());
        if (!origin.declaration ||
            (!origin.payloadBorrow && !origin.carried &&
             fieldKeys.contains({origin.declaration.index(), path}))) {
          origin.fieldPath = std::move(path);
        }
      }
      return origins;
    }
    if (const auto* temporary =
            dynamic_cast<const MaterializeNode*>(&program.tree().node(id))) {
      visited.insert(id.index());
      check(temporary->value);
      consumeArray(temporary->value);
      return {{{}, {}, id}};
    }
    if (const auto* dereference =
            dynamic_cast<const DereferenceNode*>(&program.tree().node(id))) {
      visited.insert(id.index());
      check(dereference->reference);
      const auto target = borrowedStorage.find(dereference->reference.index());
      if (target == borrowedStorage.end()) {
        logAndThrowError("Reference has no checked storage binding",
                         position(id));
      }
      for (const auto& origin : target->second) {
        if (origin.declaration) {
          requireLoan(loans.canRead(loanKey(origin.declaration),
                                    origin.loan ? loanKey(origin.loan) : ""),
                      id);
        }
      }
      requireInitialized(target->second, id);
      requireLiveStorage(target->second, id);
      auto origins = target->second;
      for (auto& origin : origins) {
        origin.referenceAccess = true;
      }
      refreshLoans(origins);
      return origins;
    }

    if (const auto* index =
            dynamic_cast<const IndexNode*>(&program.tree().node(id))) {
      visited.insert(id.index());
      StorageOrigins root;
      if (program.tree().node(index->base).category == ValueCategory::Value) {
        if (!ownedAggregate(program, program.tree().node(index->base).type)) {
          logAndThrowError(
              "Only fixed scalar array temporaries can be indexed");
        }
        check(index->base);
        auto value = index->base;
        while (true) {
          const auto& wrapper = program.tree().node(value);
          if (wrapper.kind() == SemanticNodeKind::Unsafe) {
            value = static_cast<const UnsafeNode&>(wrapper).body;
          } else if (wrapper.kind() == SemanticNodeKind::Block) {
            value = static_cast<const BlockNode&>(wrapper).operations.back();
          } else {
            break;
          }
        }
        const auto& base = program.tree().node(value);
        if (const auto* load = dynamic_cast<const LoadNode*>(&base)) {
          root = selectedStorage.at(load->storage.index());
        } else if (base.kind() != SemanticNodeKind::Construct &&
                   base.kind() != SemanticNodeKind::Call &&
                   base.kind() != SemanticNodeKind::Match &&
                   base.kind() != SemanticNodeKind::Branch) {
          logAndThrowError("Unsupported array temporary in indexed storage");
        } else {
          root = {{{}, {}, index->base}};
        }
      } else {
        root = storage(index->base);
      }
      requireInitialized(root, id);
      check(index->index);
      for (auto coordinate : index->additionalIndices) {
        requireInitialized(root, id);
        check(coordinate);
      }
      requireInitialized(root, id);
      return root;
    }
    const auto* node =
        dynamic_cast<const StorageNode*>(&program.tree().node(id));
    if (!node ||
        (!globalVariable(program, node->declaration) &&
         (!function ||
          (program.declarations().getDefinedRecord(node->declaration).owner !=
               function &&
           !capturedStorage.contains(node->declaration.index()))))) {
      logAndThrowError(
          "Scalar checking requires a global or storage owned by the current "
          "function");
    }
    if (program.declarations().getDefinedRecord(node->declaration).definition ==
            DefinitionKind::Foreign &&
        !unsafeDepth) {
      logAndThrowError(
          "Foreign global access requires an unsafe semantic boundary",
          position(id));
    }
    visited.insert(id.index());
    if (auto payload = borrowedPayloadStorage.find(node->declaration.index());
        payload != borrowedPayloadStorage.end()) {
      auto origins = payload->second;
      for (auto& origin : origins) {
        origin.payloadBorrow = true;
      }
      return origins;
    }
    if (auto capture = capturedBorrows.find(node->declaration.index());
        capture != capturedBorrows.end()) {
      StorageOrigin origin{node->declaration, node->declaration};
      origin.mutableBorrow = capture->second;
      origin.referenceAccess = true;
      return {origin};
    }
    return {{node->declaration, {}}};
  }

  /** Consume an owned aggregate value and invalidate storage read by that
   * transfer.
   */
  void consumeArray(SemanticNodeId id) {
    const auto& value = program.tree().node(id);
    if (!ownedAggregate(program, value.type)) {
      return;
    }
    if (value.kind() == SemanticNodeKind::Load) {
      const auto source = static_cast<const LoadNode&>(value).storage;
      if (!wholeArrayStorage(source)) {
        logAndThrowError("Cannot move an element out of an array");
      }
      const auto origins = selectedStorage.at(source.index());
      requireInitialized(origins, id);
      for (const auto& origin : origins) {
        const auto root = origin.declaration;
        requireUnmatchedStorage(root, id);
        if (callBorrows.contains(root.index())) {
          logAndThrowError(
              "cannot move '" +
                  program.declarations().getDefinedRecord(root).name +
                  "' while the same call borrows it",
              position(id));
        }
        const auto active = loans.getActiveLoans(loanKey(root));
        if (program.tree().node(source).kind() == SemanticNodeKind::Field &&
            origin.referenceAccess) {
          logAndThrowError("Cannot move a field through a reference",
                           position(id));
        }
        if (!active.empty() || origin.loan) {
          throw buildBorrowCheckError(
              {{"cannot move out of '" +
                    program.declarations().getDefinedRecord(root).name +
                    "' because it is borrowed",
                position(id),
                {}}});
        }
        if (root) {
          const auto key = storageKey(origin);
          initialized.erase(key);
          moves.insert_or_assign(key, id);
          for (const auto& [fieldKey, field] : fieldStorage) {
            if (below(field, origin)) {
              initialized.erase(fieldKey);
              moves.insert_or_assign(fieldKey, id);
            }
          }
        }
      }
    } else if (value.kind() == SemanticNodeKind::Convert &&
               static_cast<const ConvertNode&>(value).conversionKind ==
                   ConversionKind::UpcastInterface) {
      // Checking the upcast already transfers its input into the converted
      // owner.
    } else if (value.kind() == SemanticNodeKind::Convert &&
               static_cast<const ConvertNode&>(value).conversionKind ==
                   ConversionKind::MethodResultView) {
      consumeArray(static_cast<const ConvertNode&>(value).value);
    } else if (value.kind() == SemanticNodeKind::Evaluate) {
      consumeArray(static_cast<const EvaluateNode&>(value).result);
    } else if (value.kind() == SemanticNodeKind::Block) {
      const auto& operations = static_cast<const BlockNode&>(value).operations;
      consumeArray(operations.back());
    } else if (value.kind() == SemanticNodeKind::Unsafe) {
      consumeArray(static_cast<const UnsafeNode&>(value).body);
    } else if (value.kind() == SemanticNodeKind::Intrinsic &&
               (static_cast<const IntrinsicNode&>(value).operation ==
                    sun::intrinsics::Intrinsic::ThreadJoin ||
                static_cast<const IntrinsicNode&>(value).operation ==
                    sun::intrinsics::Intrinsic::CreateInterface ||
                static_cast<const IntrinsicNode&>(value).operation ==
                    sun::intrinsics::Intrinsic::EnumFromInt)) {
      // These operations produce a fresh result without borrowing a tracked
      // owner.
    } else if (value.kind() == SemanticNodeKind::RawMemory ||
               value.kind() == SemanticNodeKind::Constant) {
      // Unsafe raw loads and exact zero initialization have no tracked source
      // owner.
    } else if (value.kind() != SemanticNodeKind::Construct &&
               value.kind() != SemanticNodeKind::Call &&
               value.kind() != SemanticNodeKind::Match &&
               value.kind() != SemanticNodeKind::Branch) {
      logAndThrowError("Unsupported array ownership source");
    }
    if (!program.transfersOwnership(id)) {
      logAndThrowError("Owned value is missing its semantic transfer effect",
                       position(id));
    }
  }

  /** Intersect initialized storage on paths that reach the same operation. */
  static std::set<size_t> join(const std::vector<std::set<size_t>>& paths) {
    auto result = paths.front();
    for (size_t i = 1; i < paths.size(); ++i) {
      std::set<size_t> common;
      std::set_intersection(result.begin(), result.end(), paths[i].begin(),
                            paths[i].end(),
                            std::inserter(common, common.end()));
      result = std::move(common);
    }
    return result;
  }

  /** Check a resolved call operand, preserving established raw-pointer
   * conversions. For example, an i32 pointer may supply the selected i32
   * parameter.
   * @param argument Converted operand of an ordinary or intrinsic call.
   */
  void checkCallArgument(SemanticNodeId argument) {
    const auto* conversion =
        dynamic_cast<const ConvertNode*>(&program.tree().node(argument));
    const bool rawArgument =
        conversion &&
        (conversion->conversionKind == ConversionKind::DereferenceRawPointer ||
         conversion->conversionKind == ConversionKind::RawPointerAsReference);
    if (rawArgument) {
      const auto& pointer = program.types().getTypeRecord(
          program.tree().node(conversion->value).type);
      const auto& parameter = program.types().getTypeRecord(conversion->type);
      if (pointer.kind != TypeKind::Pointer ||
          pointer.element != (parameter.kind == TypeKind::Reference
                                  ? parameter.element
                                  : conversion->type)) {
        logAndThrowError(
            "Raw pointer argument does not match the selected parameter");
      }
      rawPointerArguments.insert(argument.index());
    }
    ++argumentDepth;
    check(argument);
    --argumentDepth;
    if (rawArgument) {
      rawPointerArguments.erase(argument.index());
    }
  }

 public:
  /** Start with initialized parameters and no initialized local variables. */
  SemanticUnitChecker(const SemanticUnit& program,
                      const BorrowStorageSelection& storageSelection,
                      DeclarationId function, std::set<size_t>& visited,
                      DeclarationId initializing = {})
      : program(program), function(function), visited(visited) {
    support::TimingStage setupTiming(support::timing_stages::BorrowCheckSetup);
    nextFieldKey = program.declarations().maximumLocalId();
    for (auto position : storageSelection.selectStoragePositions(function)) {
      const auto id = program.declarations().ids()[position];
      const auto& declaration = program.declarations().getDefinedRecord(id);
      auto type = declaration.getType();
      if (program.types().getTypeRecord(type).kind == TypeKind::Reference) {
        type = program.types().getTypeRecord(type).element;
      }
      collectFieldStorage(id, type, {}, declaration.name);
    }
    for (auto position : storageSelection.globalPositions) {
      const auto id = program.declarations().ids()[position];
      if (id != initializing) {
        initializeStorage({id, {}});
      }
    }
    if (function) {
      const auto& record =
          program.declarations().getDefinedRecord<CallableDeclarationRecord>(
              function);
      result = program.types().getTypeRecord(record.type).result;
      for (const auto& capture : record.captures) {
        capturedStorage.insert(capture.declaration.index());
        if (program.types().getTypeRecord(capture.type).kind ==
                TypeKind::Reference &&
            program.types()
                    .getTypeRecord(program.declarations()
                                       .getDefinedRecord(capture.declaration)
                                       .getType())
                    .kind != TypeKind::Reference) {
          capturedBorrows[capture.declaration.index()] =
              program.types().getTypeRecord(capture.type).isMutable;
        }
        initializeStorage({capture.declaration, {}});
        if (program.types().getTypeRecord(capture.type).kind ==
            TypeKind::Reference) {
          referenceTargets[capture.declaration.index()] = {
              {capture.declaration, capture.declaration, {}, {}, true}};
        } else if (containsReferences(program, capture.type)) {
          aggregateTargets[capture.declaration.index()] = {
              {capture.declaration, capture.declaration, {}, {}, true}};
        }
      }
      /** Initialize caller-supplied storage and its reference origins. */
      const auto initializeParameter = [&](DeclarationId parameter) {
        initializeStorage({parameter, {}});
        const auto parameterType =
            program.declarations().getDefinedRecord(parameter).getType();
        const auto& selected = program.types().getTypeRecord(parameterType);
        if ((selected.kind != TypeKind::Reference &&
             containsReferences(program, parameterType)) ||
            (selected.kind == TypeKind::Reference &&
             containsReferences(program, selected.element))) {
          aggregateTargets[parameter.index()] = {
              {parameter, parameter, {}, {}, true}};
        }
        if (program.types()
                .getTypeRecord(program.declarations()
                                   .getDefinedRecord(parameter)
                                   .getType())
                .kind == TypeKind::Reference) {
          referenceTargets[parameter.index()] = {
              {parameter, parameter, {}, {}, false, selected.isMutable}};
        }
      };
      if (record.receiver) {
        initializeParameter(record.receiver);
      }
      for (auto parameter : record.parameters) {
        initializeParameter(parameter);
      }
    }
  }

  /** Validate operations in evaluation order and report whether they return. */
  bool check(SemanticNodeId id) {
    if (evaluatedValues.contains(id.index())) {
      return false;
    }
    const auto& node = program.tree().node(id);
    visited.insert(id.index());
    switch (node.kind()) {
      case SemanticNodeKind::Constant:
        if ((!scalar(program, node.type) &&
             !(ownedAggregate(program, node.type) &&
               static_cast<const ConstantNode&>(node).constantEvalResult &&
               static_cast<const ConstantNode&>(node)
                       .constantEvalResult->kind ==
                   ConstantEvalResultKind::Zero)) ||
            !static_cast<const ConstantNode&>(node).constantEvalResult) {
          logAndThrowError("Scalar checking requires exact scalar constants");
        }
        return false;
      case SemanticNodeKind::RawMemory: {
        const auto& access = static_cast<const RawMemoryNode&>(node);
        if (!unsafeDepth || (!scalar(program, access.elementType) &&
                             !ownedAggregate(program, access.elementType))) {
          logAndThrowError(
              "Raw scalar memory access requires an unsafe semantic boundary");
        }
        check(access.pointer);
        check(access.index);
        if (access.storedValue) {
          checkCallArgument(access.storedValue);
          // Published ownership effects distinguish borrowed byte copies from
          // transfers. Raw transfers clear their source but leave it readable.
          if (program.transfersOwnership(access.storedValue)) {
            const auto before = initialized;
            consumeArray(access.storedValue);
            initialized = before;
          }
        }
        if (containsReferences(program, node.type)) {
          borrowedStorage[id.index()] = {{}};
        }
        return false;
      }
      case SemanticNodeKind::StaticPointerQuery: {
        check(static_cast<const StaticPointerQueryNode&>(node).pointer);
        return false;
      }
      case SemanticNodeKind::Intrinsic: {
        const auto& intrinsic = static_cast<const IntrinsicNode&>(node);
        if (sun::intrinsics::requiresUnsafeBlock(intrinsic.operation) &&
            !unsafeDepth) {
          logAndThrowError(
              "Raw memory intrinsic requires an unsafe semantic boundary");
        }
        for (auto operand : intrinsic.operands) {
          checkCallArgument(operand);
        }
        using sun::intrinsics::Intrinsic;
        if (intrinsic.operation == Intrinsic::Panic) {
          return true;
        }
        if (intrinsic.operation == Intrinsic::Spawn) {
          for (auto operand : intrinsic.operands) {
            consumeArray(operand);
          }
        }
        if ((intrinsic.operation == Intrinsic::ThreadJoin ||
             intrinsic.operation == Intrinsic::CreateInterface) &&
            containsReferences(program, node.type)) {
          borrowedStorage[id.index()] = {{{}, {}, {}}};
        }
        if (sun::intrinsics::isExceptionIntrinsic(intrinsic.operation) &&
            intrinsic.operation != Intrinsic::ReportStackTrace) {
          if (caughtBindings.empty() ||
              (intrinsic.exceptionBinding &&
               std::find(caughtBindings.begin(), caughtBindings.end(),
                         intrinsic.exceptionBinding) == caughtBindings.end())) {
            logAndThrowError(
                "Exception trace extraction requires a direct active catch "
                "binding",
                position(id));
          }
          if (intrinsic.exceptionBinding) {
            requireInitialized(intrinsic.exceptionBinding, id);
          }
          if (intrinsic.operation == Intrinsic::ExceptionTraceFrames) {
            borrowedStorage[id.index()] = {{intrinsic.exceptionBinding,
                                            {},
                                            {},
                                            intrinsic.exceptionBinding}};
          }
        }
        return false;
      }
      case SemanticNodeKind::TypeTest:
        check(static_cast<const TypeTestNode&>(node).operand);
        return false;
      case SemanticNodeKind::TypeQuery: {
        const auto& query = static_cast<const TypeQueryNode&>(node);
        const auto& target = program.types().getTypeRecord(query.queriedType);
        if (!borrowable(program, query.queriedType) &&
            !(target.kind == TypeKind::Reference &&
              borrowable(program, target.element))) {
          logAndThrowError("Unsupported storage type in semantic layout query");
        }
        return false;
      }
      case SemanticNodeKind::Floating: {
        const auto& operation = static_cast<const FloatingNode&>(node);
        if (!floating(program, node.type)) {
          logAndThrowError("Unsupported floating operation type");
        }
        check(operation.left);
        if (operation.right) {
          check(operation.right);
        }
        return false;
      }
      case SemanticNodeKind::IntegerBinary: {
        const auto& binary = static_cast<const IntegerBinaryNode&>(node);
        if (!integer(program, node.type) &&
            program.types().getTypeRecord(node.type).kind != TypeKind::Bool) {
          logAndThrowError("Unsupported integer operation type");
        }
        check(binary.left);
        check(binary.right);
        return false;
      }
      case SemanticNodeKind::Compare: {
        const auto& comparison = static_cast<const CompareNode&>(node);
        if (!scalar(program, program.tree().node(comparison.left).type)) {
          logAndThrowError("Unsupported scalar comparison type");
        }
        check(comparison.left);
        check(comparison.right);
        return false;
      }
      case SemanticNodeKind::Convert: {
        const auto& selected = static_cast<const ConvertNode&>(node);
        if (selected.conversionKind == ConversionKind::UpcastInterface) {
          check(selected.value);
          borrowedStorage[id.index()] =
              borrowedStorage.at(selected.value.index());
          consumeArray(selected.value);
          return false;
        }
        if (selected.conversionKind == ConversionKind::PassValue &&
            program.types().getTypeRecord(node.type).kind == TypeKind::Lambda) {
          check(selected.value);
          borrowedStorage[id.index()] =
              borrowedStorage.at(selected.value.index());
          return false;
        }
        if (selected.conversionKind == ConversionKind::MethodResultView) {
          const auto& input = program.tree().node(selected.value);
          const auto* call = dynamic_cast<const CallNode*>(&input);
          if (!(call && call->callee == selected.method &&
                isReadOnlyView(program, input.type, node.type)) &&
              !methodReturnViews.contains(id.index())) {
            logAndThrowError(
                "Method result view is outside its selected receiver or return "
                "contract");
          }
          check(selected.value);
          if (carriesReferences(selected.value)) {
            borrowedStorage[id.index()] =
                borrowedStorage.at(selected.value.index());
          }
          return false;
        }
        if (selected.conversionKind == ConversionKind::DereferenceRawPointer) {
          if (!rawPointerArguments.contains(id.index()) ||
              !scalar(program, node.type)) {
            logAndThrowError(
                "Implicit raw pointer reads require a selected scalar argument "
                "conversion");
          }
          check(selected.value);
          return false;
        }
        if (selected.conversionKind == ConversionKind::AddressOf) {
          storage(selected.value);
          return false;
        }
        if (selected.conversionKind == ConversionKind::RawPointerAsReference) {
          if (!unsafeDepth && !rawPointerArguments.contains(id.index())) {
            logAndThrowError(
                "Raw reference conversion requires an unsafe semantic "
                "boundary");
          }
          check(selected.value);
          StorageOrigins origins{{{}, {}, {}, {}}};
          if (selected.retainPointerLifetime) {
            const auto& pointer = static_cast<const LoadNode&>(
                program.tree().node(selected.value));
            origins.clear();
            for (const auto& source : storage(pointer.storage)) {
              origins.push_back({{},
                                 {},
                                 source.temporary,
                                 source.declaration ? source.declaration
                                                    : source.lifetimeAnchor});
            }
          }
          borrowedStorage[id.index()] = std::move(origins);
          return false;
        }
        if (selected.conversionKind == ConversionKind::EnumToInteger ||
            selected.conversionKind == ConversionKind::NullToPointer ||
            selected.conversionKind == ConversionKind::StaticToRawPointer) {
          check(selected.value);
          return false;
        }
        const auto& conversion = static_cast<const ConvertNode&>(node);
        if (conversion.conversionKind == ConversionKind::Borrow ||
            conversion.conversionKind == ConversionKind::BorrowMutable ||
            conversion.conversionKind == ConversionKind::ArrayToView ||
            conversion.conversionKind == ConversionKind::BorrowInterface) {
          auto root = storage(conversion.value);
          for (auto& origin : root) {
            origin.mutableBorrow =
                program.types().getTypeRecord(node.type).isMutable;
          }
          requireInitialized(root, id);
          requireLiveStorage(root, id);
          for (const auto& origin : root) {
            if (!origin.declaration || origin.carried) {
              continue;
            }
            if (program.types().getTypeRecord(node.type).isMutable &&
                program.declarations()
                        .getDefinedRecord(origin.declaration)
                        .getKind() != DeclarationKind::Parameter) {
              for (const auto& [owner, retained] : aggregateTargets) {
                if (owner == origin.declaration.index() ||
                    (origin.accessOwner &&
                     owner == origin.accessOwner.index()) ||
                    expiredStorage.contains(owner) ||
                    !initialized.contains(owner)) {
                  continue;
                }
                if (std::any_of(retained.begin(), retained.end(),
                                [&](const auto& borrow) {
                                  return !borrow.carried &&
                                         borrow.declaration ==
                                             origin.declaration;
                                })) {
                  throw buildBorrowCheckError(
                      {{"cannot modify '" +
                            program.declarations()
                                .getDefinedRecord(origin.declaration)
                                .name +
                            "' while an owner retains its storage through a "
                            "borrow",
                        position(id),
                        {}}});
                }
              }
            }
            if (!origin.loan &&
                !loans.isActiveRef(loanKey(origin.declaration)) &&
                !containsReferences(program,
                                    program.declarations()
                                        .getDefinedRecord(origin.declaration)
                                        .getType()) &&
                (scalar(program, program.declarations()
                                     .getDefinedRecord(origin.declaration)
                                     .getType()) ||
                 !origin.fieldPath.empty())) {
              continue;
            }
            requireLoan(
                program.types().getTypeRecord(node.type).isMutable
                    ? (origin.loan
                           ? loans.canMutateThroughRef(loanKey(origin.loan))
                           : loans.canMutateDirectly(
                                 loanKey(origin.declaration)))
                    : loans.canRead(loanKey(origin.declaration),
                                    origin.loan ? loanKey(origin.loan) : ""),
                id);
          }
          if (program.types().getTypeRecord(node.type).isMutable) {
            requireMutableStorage(conversion.value);
            for (const auto& origin : root) {
              if (!origin.declaration) {
                continue;
              }
              const auto& declaration =
                  program.declarations().getDefinedRecord(origin.declaration);
              if (declaration.getKind() == DeclarationKind::Variable &&
                  static_cast<const VariableDeclarationRecord&>(declaration)
                      .isConst) {
                logAndThrowError(
                    "Cannot take a mutable borrow of constant storage",
                    position(id));
              }
            }
          }
          borrowedStorage[id.index()] = root;
          return false;
        }
        auto source = program.tree().node(conversion.value).type;
        if (conversion.conversionKind == ConversionKind::Bitcast) {
          if (program.types().getTypeRecord(source).kind == TypeKind::Pointer &&
              program.types().getTypeRecord(node.type).kind ==
                  TypeKind::Pointer &&
              !conversion.integerConversion && !conversion.floatingConversion) {
            check(conversion.value);
            return false;
          }
          if ((!integer(program, source) && !floating(program, source) &&
               program.types().getTypeRecord(source).kind != TypeKind::Char) ||
              (!integer(program, node.type) && !floating(program, node.type)) ||
              scalarWidth(program, source) != scalarWidth(program, node.type) ||
              conversion.integerConversion || conversion.floatingConversion) {
            logAndThrowError("Bitcast requires equal-width numeric operands");
          }
          check(conversion.value);
          return false;
        }
        if (floating(program, source) || floating(program, node.type)) {
          if (!conversion.floatingConversion || conversion.integerConversion ||
              conversion.conversionKind != ConversionKind::ExplicitCast) {
            logAndThrowError(
                "Floating conversion has no selected representation operation");
          }
          const bool fromFloat = floating(program, source);
          const bool toFloat = floating(program, node.type);
          const bool fromInteger =
              integer(program, source) ||
              program.types().getTypeRecord(source).kind == TypeKind::Bool;
          const bool toInteger =
              integer(program, node.type) ||
              program.types().getTypeRecord(node.type).kind == TypeKind::Bool;
          bool valid = false;
          switch (*conversion.floatingConversion) {
            case FloatingConversion::Extend:
              valid = fromFloat && toFloat &&
                      scalarWidth(program, source) <
                          scalarWidth(program, node.type);
              break;
            case FloatingConversion::Truncate:
              valid = fromFloat && toFloat &&
                      scalarWidth(program, source) >
                          scalarWidth(program, node.type);
              break;
            case FloatingConversion::FromSigned:
            case FloatingConversion::FromUnsigned:
              valid = fromInteger && toFloat;
              break;
            case FloatingConversion::ToSigned:
            case FloatingConversion::ToUnsigned:
              valid = fromFloat && toInteger;
              break;
          }
          if (!valid) {
            logAndThrowError(
                "Floating conversion has incompatible operand types: " +
                    program.types().getTypeRecord(source).name + " to " +
                    program.types().getTypeRecord(node.type).name,
                position(id));
          }
          check(conversion.value);
          return false;
        }
        if (conversion.floatingConversion) {
          logAndThrowError(
              "Integer conversion cannot select a floating operation");
        }
        if (!scalar(program, source) || !scalar(program, node.type) ||
            (conversion.conversionKind != ConversionKind::WidenNumeric &&
             conversion.conversionKind != ConversionKind::ExplicitCast &&
             conversion.conversionKind != ConversionKind::SignExtendInteger &&
             conversion.conversionKind != ConversionKind::SignExtendBoolean) ||
            ((conversion.conversionKind == ConversionKind::WidenNumeric ||
              (conversion.conversionKind == ConversionKind::SignExtendInteger ||
               conversion.conversionKind ==
                   ConversionKind::SignExtendBoolean)) &&
             scalarWidth(program, source) >= scalarWidth(program, node.type))) {
          logAndThrowError("Unsupported scalar integer conversion");
        }
        if (!conversion.integerConversion) {
          logAndThrowError("Scalar conversion has no selected bit operation");
        }
        const auto fromWidth = scalarWidth(program, source);
        const auto toWidth = scalarWidth(program, node.type);
        bool valid = false;
        switch (*conversion.integerConversion) {
          case IntegerConversion::PreserveBits:
            valid = fromWidth == toWidth;
            break;
          case IntegerConversion::SignExtend:
          case IntegerConversion::ZeroExtend:
            valid = fromWidth < toWidth;
            break;
          case IntegerConversion::Truncate:
            valid = fromWidth > toWidth;
            break;
        }
        if (!valid) {
          logAndThrowError(
              "Scalar conversion bit operation has incompatible widths");
        }
        check(conversion.value);
        return false;
      }
      case SemanticNodeKind::Construct: {
        const auto& construct = static_cast<const ConstructNode&>(node);
        temporaryCaptureLoans.emplace_back();
        if (!ownedAggregate(program, node.type)) {
          logAndThrowError(
              "Unsupported aggregate construction in ownership checking");
        }
        StorageOrigins retained;
        for (auto argument : construct.arguments) {
          checkCallArgument(argument);
        }
        const auto previousBorrows = callBorrows;
        for (auto argument : construct.arguments) {
          if (carriesReferences(argument)) {
            const auto& origins = borrowedStorage.at(argument.index());
            requireLiveStorage(origins, argument);
            requireInitialized(origins, argument);
            retained.insert(retained.end(), origins.begin(), origins.end());
            for (const auto& origin : origins) {
              if (origin.declaration && !origin.carried) {
                callBorrows.insert(origin.declaration.index());
              }
            }
          }
        }
        for (auto argument : construct.arguments) {
          if (construct.constructor || construct.variant) {
            requireTransferableEnvironment(argument, id);
          }
          consumeArray(argument);
        }
        if (construct.constructor &&
            program.types()
                .getTypeRecord(program.declarations()
                                   .getDefinedRecord(construct.constructor)
                                   .getType())
                .canThrow) {
          recordExceptionalEdge();
        }
        callBorrows = previousBorrows;
        if (!containsReferences(program, node.type)) {
          retainFrameOrigins(retained);
        }
        if (containsReferences(program, node.type) || !retained.empty()) {
          retainOrigins(retained, scopeDepth, id);
          borrowedStorage[id.index()] = std::move(retained);
        }
        finishCallLoans();
        return false;
      }
      case SemanticNodeKind::Load: {
        const auto place = static_cast<const LoadNode&>(node).storage;
        auto declaration = storage(place);
        requireInitialized(declaration, id);
        selectedStorage[place.index()] = declaration;
        if (program.types().getTypeRecord(node.type).kind ==
            TypeKind::Reference) {
          StorageOrigins targets;
          for (const auto& origin : declaration) {
            const auto& bound =
                program.tree().node(place).kind() == SemanticNodeKind::Field
                    ? aggregateTargets[origin.declaration.index()]
                    : referenceTargets.at(origin.declaration.index());
            targets.insert(targets.end(), bound.begin(), bound.end());
          }
          borrowedStorage[id.index()] = std::move(targets);
        } else if (containsReferences(program, node.type) ||
                   ownedAggregate(program, node.type)) {
          StorageOrigins targets;
          for (const auto& origin : declaration) {
            const auto& retained = aggregateTargets[origin.declaration.index()];
            targets.insert(targets.end(), retained.begin(), retained.end());
          }
          requireLiveStorage(targets, id);
          requireInitialized(targets, id);
          borrowedStorage[id.index()] = std::move(targets);
        }
        return false;
      }
      case SemanticNodeKind::ArrayQuery: {
        const auto& query = static_cast<const ArrayQueryNode&>(node);
        check(query.array);
        if (query.dimension) {
          check(query.dimension);
        }
        return false;
      }
      case SemanticNodeKind::Assign: {
        const auto& assign = static_cast<const AssignNode&>(node);
        auto destinations = storage(assign.storage);
        const auto declaration = destinations.size() == 1
                                     ? destinations.front().declaration
                                     : DeclarationId{};
        if (assign.initializes && program.tree().node(assign.storage).kind() ==
                                      SemanticNodeKind::Field) {
          if (!function ||
              !program.declarations()
                   .getDefinedRecord<FunctionDeclarationRecord>(function)
                   .isConstructor) {
            logAndThrowError("Only a constructor may start a field's lifetime");
          }
        } else if (assign.initializes) {
          if (!declaration || initialized.contains(declaration.index()) ||
              program.declarations().getDefinedRecord(declaration).getKind() !=
                  DeclarationKind::Variable ||
              program.tree().node(assign.storage).kind() !=
                  SemanticNodeKind::Storage) {
            logAndThrowError("Scalar storage cannot be initialized twice");
          }
          localScopes[declaration.index()] = scopeDepth;
          storageOrder[declaration.index()] = ++nextStorageOrder;
          expiredStorage.erase(declaration.index());
        } else {
          requireMutableStorage(assign.storage);
          for (const auto& destination : destinations) {
            if (!destination.payloadBorrow) {
              requireUnmatchedStorage(destination.declaration, id);
            }
            if (!destination.declaration) {
              continue;
            }
            const auto& record = program.declarations().getDefinedRecord(
                destination.declaration);
            if (!initialized.contains(destination.declaration.index()) &&
                !ownedAggregate(program, record.getType())) {
              logAndThrowError(
                  "Cannot replace scalar storage before initialization");
            }
            if (record.getKind() == DeclarationKind::Variable &&
                static_cast<const VariableDeclarationRecord&>(record).isConst) {
              logAndThrowError("Cannot replace constant scalar storage");
            }
          }
        }
        std::optional<StorageOrigins> previous;
        if (auto bound = boundStorage.find(assign.storage.index());
            bound != boundStorage.end()) {
          previous = bound->second;
        }
        boundStorage.insert_or_assign(assign.storage.index(), destinations);
        bool savedResult = false;
        if (assign.resultValue) {
          if (!scalar(program, node.type) &&
              !ownedAggregate(program, node.type)) {
            logAndThrowError("Unsupported assignment result ownership");
          }
          check(assign.resultValue);
          savedResult =
              evaluatedValues.insert(assign.resultValue.index()).second;
        }
        check(assign.value);
        if (program.types()
                    .getTypeRecord(program.tree().node(assign.storage).type)
                    .kind == TypeKind::Reference &&
            program.tree().node(assign.storage).kind() !=
                SemanticNodeKind::Field) {
          const auto* borrow = dynamic_cast<const ConvertNode*>(
              &program.tree().node(assign.value));
          if (!assign.initializes || !borrow ||
              (borrow->conversionKind != ConversionKind::Borrow &&
               borrow->conversionKind != ConversionKind::BorrowMutable &&
               borrow->conversionKind != ConversionKind::ArrayToView &&
               borrow->conversionKind != ConversionKind::BorrowInterface)) {
            logAndThrowError("Reference binding requires a selected borrow");
          }
          auto origins = borrowedStorage.at(assign.value.index());
          if (origins.empty() || std::any_of(origins.begin(), origins.end(),
                                             [](const StorageOrigin& origin) {
                                               return bool(origin.temporary);
                                             })) {
            logAndThrowError(
                "reference must be bound to a variable, not a temporary",
                position(id));
          }
          std::set<size_t> borrowed;
          for (auto& origin : origins) {
            if (origin.declaration && !origin.loan) {
              if (borrowed.insert(origin.declaration.index()).second) {
                requireLoan(
                    loans.addBorrow(
                        loanKey(origin.declaration), loanKey(declaration),
                        program.types()
                                .getTypeRecord(
                                    program.tree().node(assign.value).type)
                                .isMutable
                            ? BorrowKind::Mutable
                            : BorrowKind::Shared,
                        scopeDepth, position(id)),
                    id);
              }
              origin.loan = declaration;
            }
          }
          referenceTargets[declaration.index()] = std::move(origins);
        } else if (!assign.initializes) {
          for (const auto& destination : destinations) {
            if (destination.loan) {
              requireLoan(loans.canMutateThroughRef(loanKey(destination.loan)),
                          id);
            } else if (destination.declaration &&
                       ownedAggregate(
                           program, program.tree().node(assign.storage).type)) {
              requireLoan(
                  loans.canMutateDirectly(loanKey(destination.declaration)),
                  id);
            }
          }
        }
        if (program.types()
                    .getTypeRecord(program.tree().node(assign.value).type)
                    .kind == TypeKind::Lambda &&
            declaration) {
          const auto targets = callableContracts(assign.value);
          auto& retained = callableTargets[declaration.index()];
          for (const auto& contract : targets) {
            if (std::find(retained.begin(), retained.end(), contract) ==
                retained.end()) {
              retained.push_back(contract);
            }
          }
          if (program.tree().node(assign.storage).kind() ==
              SemanticNodeKind::Field) {
            bool constructor =
                function &&
                program.declarations().getDefinedRecord(function).getKind() ==
                    DeclarationKind::Function &&
                program.declarations()
                    .getDefinedRecord<FunctionDeclarationRecord>(function)
                    .isConstructor;
            for (const auto& origin :
                 borrowedStorage.at(assign.value.index())) {
              for (const auto& destination : destinations) {
                requireEnvironmentOutlives(origin, destination, id,
                                           constructor);
              }
            }
          }
        }
        if (carriesReferences(assign.value) &&
            (program.types()
                     .getTypeRecord(program.tree().node(assign.value).type)
                     .kind != TypeKind::Reference ||
             program.tree().node(assign.storage).kind() ==
                 SemanticNodeKind::Field)) {
          auto origins = borrowedStorage.at(assign.value.index());
          requireLiveStorage(origins, id);
          retainOrigins(origins, scopeDepth, id);
          for (const auto& destination : destinations) {
            if (!destination.declaration) {
              continue;
            }
            const auto target = destination.declaration.index();
            for (const auto& origin : origins) {
              if (origin.temporary) {
                logAndThrowError(
                    "Cannot retain a reference to temporary storage",
                    position(id));
              }
              if (origin.lifetimeAnchor &&
                  localScopes.contains(origin.lifetimeAnchor.index()) &&
                  (globalVariable(program, destination.declaration) ||
                   localScopes.at(origin.lifetimeAnchor.index()) >
                       (localScopes.contains(target) ? localScopes.at(target)
                                                     : 0))) {
                throw buildBorrowCheckError(
                    {{"cannot store this lambda beyond the lifetime of its "
                      "captured environment",
                      position(id),
                      {}}});
              }
              if (origin.declaration && !origin.carried &&
                  !globalVariable(program, origin.declaration)) {
                const auto source = origin.declaration.index();
                const auto sourceScope =
                    localScopes.contains(source) ? localScopes.at(source) : 0;
                const auto targetScope =
                    localScopes.contains(target) ? localScopes.at(target) : 0;
                if (source == target) {
                  throw buildBorrowCheckError(
                      {{"cannot store a sibling reference inside the same "
                        "movable object",
                        position(id),
                        {}}});
                }
                if (sourceScope > targetScope ||
                    (sourceScope == targetScope &&
                     storageOrder.contains(source) &&
                     storageOrder.contains(target) &&
                     storageOrder.at(source) > storageOrder.at(target))) {
                  throw buildBorrowCheckError(
                      {{"cannot store this value in '" +
                            program.declarations()
                                .getDefinedRecord(destination.declaration)
                                .name +
                            "' beyond the lifetime of borrowed storage",
                        position(id),
                        {}}});
                }
              }
              auto& retained = aggregateTargets[target];
              if (std::find(retained.begin(), retained.end(), origin) ==
                  retained.end()) {
                retained.push_back(origin);
              }
              if (origin.declaration) {
                loans.retainBorrows(
                    loanKey(origin.declaration),
                    localScopes.contains(target) ? localScopes.at(target) : 0);
              }
            }
          }
        }
        if (savedResult) {
          evaluatedValues.erase(assign.resultValue.index());
        }
        if (program.tree().node(assign.storage).kind() ==
            SemanticNodeKind::Index) {
          requireTransferableEnvironment(assign.value, id);
        }
        consumeArray(assign.value);
        if (previous) {
          boundStorage.insert_or_assign(assign.storage.index(), *previous);
        } else {
          boundStorage.erase(assign.storage.index());
        }
        if (program.tree().node(assign.storage).kind() ==
            SemanticNodeKind::Index) {
          requireInitialized(destinations, assign.storage);
        } else {
          for (const auto& destination : destinations) {
            if (destination.declaration) {
              initializeStorage(destination);
            }
          }
        }
        return false;
      }
      case SemanticNodeKind::Evaluate: {
        const auto& evaluation = static_cast<const EvaluateNode&>(node);
        if (!scalar(program, node.type) &&
            !ownedAggregate(program, node.type) &&
            program.types().getTypeRecord(node.type).kind !=
                TypeKind::Reference) {
          logAndThrowError("Unsupported ordered evaluation result");
        }
        const auto previousValues = evaluatedValues;
        const auto previousStorage = boundStorage;
        for (auto binding : evaluation.bindings) {
          if (program.tree().node(binding).category == ValueCategory::Storage) {
            boundStorage[binding.index()] = storage(binding);
          } else {
            check(binding);
            evaluatedValues.insert(binding.index());
          }
        }
        const bool exits = evaluation.operation && check(evaluation.operation);
        check(evaluation.result);
        if (carriesReferences(evaluation.result)) {
          borrowedStorage[id.index()] =
              borrowedStorage.at(evaluation.result.index());
        }
        evaluatedValues = previousValues;
        boundStorage = previousStorage;
        return exits;
      }
      case SemanticNodeKind::Closure: {
        const auto& closure = static_cast<const ClosureNode&>(node);
        StorageOrigins origins;
        if (!closure.captures.empty() && !closure.boundMethod) {
          if (!closure.environment) {
            logAndThrowError("Captured closure has no environment lifetime");
          }
          requireInitialized(closure.environment, id);
          origins.push_back({{}, {}, {}, closure.environment});
        }
        for (const auto& capture : closure.captures) {
          if (capture.mode == CaptureMode::Borrow ||
              capture.mode == CaptureMode::BorrowMutable) {
            auto captured = storage(capture.value);
            requireInitialized(captured, id);
            requireLiveStorage(captured, id);
            if (capture.mode == CaptureMode::BorrowMutable) {
              requireMutableStorage(capture.value);
            }
            for (auto& origin : captured) {
              origin.mutableBorrow = capture.mode == CaptureMode::BorrowMutable;
              if (closure.boundMethod && origin.declaration &&
                  !origin.carried &&
                  program.declarations()
                          .getDefinedRecord(origin.declaration)
                          .getKind() != DeclarationKind::Parameter) {
                origin.lifetimeAnchor = origin.declaration;
              }
            }
            std::set<size_t> acquired;
            for (const auto& origin : captured) {
              if (origin.declaration && !origin.loan && !origin.carried) {
                acquired.insert(origin.declaration.index());
              }
            }
            retainOrigins(captured, scopeDepth, id);
            if (argumentDepth && !temporaryCaptureLoans.empty()) {
              temporaryCaptureLoans.back().insert(acquired.begin(),
                                                  acquired.end());
            }
            origins.insert(origins.end(), captured.begin(), captured.end());
            continue;
          }
          if (capture.mode == CaptureMode::Move) {
            check(capture.value);
            consumeArray(capture.value);
            if (carriesReferences(capture.value)) {
              const auto& captured = borrowedStorage.at(capture.value.index());
              origins.insert(origins.end(), captured.begin(), captured.end());
            }
            continue;
          }
          if (capture.mode != CaptureMode::Copy ||
              (!scalar(program, program.tree().node(capture.value).type) &&
               program.types()
                       .getTypeRecord(program.tree().node(capture.value).type)
                       .kind != TypeKind::Reference)) {
            logAndThrowError("Unverified closure capture ownership");
          }
          check(capture.value);
          if (carriesReferences(capture.value)) {
            const auto& captured = borrowedStorage.at(capture.value.index());
            origins.insert(origins.end(), captured.begin(), captured.end());
          }
        }
        borrowedStorage[id.index()] = std::move(origins);
        return false;
      }
      case SemanticNodeKind::FunctionValue: {
        const auto& value = static_cast<const FunctionValueNode&>(node);
        if (program.declarations()
                    .getDefinedRecord(value.function)
                    .definition != DefinitionKind::Executable &&
            program.declarations()
                    .getDefinedRecord(value.function)
                    .definition != DefinitionKind::Foreign &&
            program.declarations()
                    .getDefinedRecord(value.function)
                    .definition != DefinitionKind::Imported) {
          logAndThrowError(
              "Function values require a migrated callable target");
        }
        return false;
      }
      case SemanticNodeKind::Call: {
        const auto& call = static_cast<const CallNode&>(node);
        temporaryCaptureLoans.emplace_back();
        if (!call.initializedFields.empty()) {
          logAndThrowError(
              "Interface and constructor calls require their ownership "
              "contracts");
        }
        if (call.callable) {
          checkCallArgument(call.callable);
        }
        const auto& signature = program.types().getTypeRecord(call.signature);
        if (signature.requiresUnsafe && !unsafeDepth) {
          logAndThrowError("Unsafe call requires an unsafe semantic boundary");
        }
        for (auto argument : call.arguments) {
          checkCallArgument(argument);
        }
        if (call.callee) {
          const auto& callee =
              program.declarations()
                  .getDefinedRecord<CallableDeclarationRecord>(call.callee);
          checkEnvironmentArguments(call, {&callee.lifetimes, callee.receiver},
                                    id);
        } else if (call.callable) {
          for (const auto& contract : callableContracts(call.callable)) {
            checkEnvironmentArguments(call, contract, id);
          }
        }
        const auto previousBorrows = callBorrows;
        StorageOrigins returnOrigins;
        if (call.callable &&
            containsReferences(program,
                               program.tree().node(call.callable).type)) {
          returnOrigins = borrowedStorage.at(call.callable.index());
          requireLiveStorage(returnOrigins, id);
          for (const auto& origin : returnOrigins) {
            if (origin.declaration && !origin.carried) {
              callBorrows.insert(origin.declaration.index());
            }
          }
        }
        for (auto argument : call.arguments) {
          if (auto borrowed = borrowedStorage.find(argument.index());
              borrowed != borrowedStorage.end()) {
            requireInitialized(borrowed->second, argument);
            for (const auto& origin : borrowed->second) {
              if (origin.declaration && !origin.carried) {
                callBorrows.insert(origin.declaration.index());
              }
              if (call.usesIndexProtocol &&
                  argument != call.arguments.front()) {
                continue;
              }
              if (std::find(returnOrigins.begin(), returnOrigins.end(),
                            origin) == returnOrigins.end()) {
                returnOrigins.push_back(origin);
              }
            }
          }
        }
        for (auto argument : call.arguments) {
          requireTransferableEnvironment(argument, id);
          consumeArray(argument);
        }
        if (call.callee) {
          const auto& callee =
              program.declarations()
                  .getDefinedRecord<FunctionDeclarationRecord>(call.callee);
          if (callee.owner &&
              program.declarations().getDefinedRecord(callee.owner).getKind() ==
                  DeclarationKind::Class &&
              program.declarations()
                      .getDefinedRecord<ClassDeclarationRecord>(callee.owner)
                      .destructor == call.callee) {
            for (const auto& origin :
                 borrowedStorage.at(call.arguments.front().index())) {
              requireUnmatchedStorage(origin.declaration, id);
            }
          }
        }
        callBorrows = previousBorrows;
        if (signature.canThrow) {
          recordExceptionalEdge();
        }
        if (!containsReferences(program, node.type)) {
          retainFrameOrigins(returnOrigins);
        }
        if (containsReferences(program, node.type) ||
            (ownedAggregate(program, node.type) && !returnOrigins.empty())) {
          if (returnOrigins.empty()) {
            returnOrigins.push_back({{}, {}, {}});
          }
          for (const auto& origin : returnOrigins) {
            if (origin.loan) {
              for (auto& pending : temporaryCaptureLoans) {
                pending.erase(origin.loan.index());
              }
              if (origin.declaration) {
                loans.retainBorrows(loanKey(origin.declaration), scopeDepth);
              }
            }
          }
          borrowedStorage[id.index()] = std::move(returnOrigins);
        }
        finishCallLoans();
        return false;
      }
      case SemanticNodeKind::Throw: {
        const auto& raised = static_cast<const ThrowNode&>(node);
        if (raised.value) {
          check(raised.value);
          consumeArray(raised.value);
        } else {
          if (caughtBindings.empty()) {
            logAndThrowError("Bare throw has no active handler", position(id));
          }
          if (caughtBindings.back()) {
            requireInitialized(caughtBindings.back(), id);
          }
        }
        recordExceptionalEdge();
        return true;
      }
      case SemanticNodeKind::Try: {
        const auto& guarded = static_cast<const TryNode&>(node);
        const auto before = initialized;
        exceptionalStates.emplace_back();
        const bool exits = check(guarded.body);
        const auto normal = initialized;
        auto states = std::move(exceptionalStates.back());
        exceptionalStates.pop_back();
        if (states.empty()) {
          states.push_back(before);
        }
        const auto entering = join(states);
        std::vector<std::set<size_t>> continuing;
        if (!exits) {
          continuing.push_back(normal);
        }
        for (const auto& handler : guarded.handlers) {
          initialized = entering;
          ++scopeDepth;
          if (handler.binding) {
            initializeStorage({handler.binding, {}});
            localScopes[handler.binding.index()] = scopeDepth;
            storageOrder[handler.binding.index()] = nextStorageOrder++;
            expiredStorage.erase(handler.binding.index());
          }
          caughtBindings.push_back(handler.binding);
          const bool handlerExits = check(handler.body);
          caughtBindings.pop_back();
          leaveScope();
          if (!handlerExits) {
            continuing.push_back(initialized);
          }
        }
        initialized = continuing.empty() ? before : join(continuing);
        return continuing.empty();
      }
      case SemanticNodeKind::Return: {
        if (!function) {
          logAndThrowError(
              "A global initializer cannot return from a function");
        }
        const auto& ret = static_cast<const ReturnNode&>(node);
        if (ret.value) {
          if ((!scalar(program, result) && !ownedAggregate(program, result) &&
               program.types().getTypeRecord(result).kind !=
                   TypeKind::Reference) ||
              program.tree().node(ret.value).type != result) {
            logAndThrowError(
                "Semantic return type does not match the function result");
          }
          const auto* view =
              dynamic_cast<const ConvertNode*>(&program.tree().node(ret.value));
          if (view &&
              view->conversionKind == ConversionKind::MethodResultView &&
              view->method == function &&
              program.declarations()
                  .getDefinedRecord<FunctionDeclarationRecord>(function)
                  .isConstMethod &&
              isReadOnlyView(program, result,
                             program.tree().node(view->value).type)) {
            methodReturnViews.insert(ret.value.index());
          }
          check(ret.value);
          methodReturnViews.erase(ret.value.index());
          if (carriesReferences(ret.value)) {
            for (const auto& origin : borrowedStorage.at(ret.value.index())) {
              if (origin.temporary ||
                  (origin.lifetimeAnchor &&
                   !globalVariable(program, origin.lifetimeAnchor) &&
                   program.declarations()
                           .getDefinedRecord(origin.lifetimeAnchor)
                           .getKind() != DeclarationKind::Parameter) ||
                  (origin.declaration &&
                   !globalVariable(program, origin.declaration) &&
                   (program.declarations()
                            .getDefinedRecord(origin.declaration)
                            .getKind() != DeclarationKind::Parameter ||
                    (!origin.carried &&
                     program.types()
                             .getTypeRecord(
                                 program.declarations()
                                     .getDefinedRecord(origin.declaration)
                                     .getType())
                             .kind != TypeKind::Reference)))) {
                throw buildBorrowCheckError(
                    {{isClassValue(program, result)
                          ? "cannot return a value that stores references to "
                            "local storage - what it points into lives in this "
                            "frame"
                      : origin.payloadBorrow
                          ? "Cannot return a dangling reference to a match "
                            "payload"
                          : "Cannot return a reference to local storage",
                      position(id),
                      {}}});
              }
            }
          }
          consumeArray(ret.value);
        } else if (program.types().getTypeRecord(result).kind !=
                   TypeKind::Void) {
          logAndThrowError("Semantic return requires a value");
        }
        requireRestoredCaptures(id);
        return true;
      }
      case SemanticNodeKind::Loop: {
        const auto& loop = static_cast<const LoopNode&>(node);
        if (node.category != ValueCategory::Statement ||
            program.types().getTypeRecord(node.type).kind != TypeKind::Void) {
          logAndThrowError("Scalar loop must be a void statement");
        }
        if (loop.condition) {
          check(loop.condition);
        }
        const auto before = initialized;
        loops.push_back({id, {}, {}});
        const bool exits = check(loop.body);
        if (!exits && reachable) {
          loops.back().continues.push_back(initialized);
        }
        auto flow = std::move(loops.back());
        loops.pop_back();
        initialized = flow.continues.empty() ? before : join(flow.continues);
        // Validate the step even when no body path reaches it, without adding
        // unreachable exits to an enclosing loop.
        const bool wasReachable = reachable;
        reachable = reachable && !flow.continues.empty();
        if (loop.step) {
          check(loop.step);
        }
        reachable = wasReachable;
        if (!flow.continues.empty()) {
          for (auto key : before) {
            if (initialized.contains(key)) {
              continue;
            }
            const auto field = fieldStorage.find(key);
            const auto declaration = field == fieldStorage.end()
                                         ? DeclarationId(key)
                                         : field->second.root;
            const auto type = field == fieldStorage.end()
                                  ? program.declarations()
                                        .getDefinedRecord(declaration)
                                        .getType()
                                  : field->second.type;
            if (!ownedAggregate(program, type)) {
              continue;
            }
            const auto name =
                field == fieldStorage.end()
                    ? program.declarations().getDefinedRecord(declaration).name
                    : field->second.name;
            throw buildBorrowCheckError(
                {{"'" + name +
                      "' is moved inside a loop, so the next iteration would "
                      "use what is already gone. "
                      "Move it once outside the loop, borrow it with 'ref', "
                      "copy it with clone(), "
                      "or assign a value back into it before the iteration "
                      "ends",
                  position(moves.contains(key) ? moves.at(key) : id),
                  {}}});
          }
        }
        flow.breaks.push_back(before);
        initialized = join(flow.breaks);
        return false;
      }
      case SemanticNodeKind::LoopExit: {
        const auto& exit = static_cast<const LoopExitNode&>(node);
        if (node.category != ValueCategory::Statement ||
            program.types().getTypeRecord(node.type).kind != TypeKind::Void) {
          logAndThrowError("Scalar loop exit must be a void statement");
        }
        if (loops.empty() || loops.back().id != exit.loop) {
          logAndThrowError(
              "Scalar loop exit targets a different control-flow scope");
        }
        if (reachable) {
          (exit.isContinue ? loops.back().continues : loops.back().breaks)
              .push_back(initialized);
        }
        return true;
      }
      case SemanticNodeKind::Branch: {
        const auto& branch = static_cast<const BranchNode&>(node);
        if (node.category != ValueCategory::Value &&
            (node.category != ValueCategory::Statement ||
             program.types().getTypeRecord(node.type).kind != TypeKind::Void)) {
          logAndThrowError("Scalar branch must be a value or a void statement");
        }
        check(branch.condition);
        const auto before = initialized;
        const bool thenReturns = check(branch.thenBlock);
        if (!thenReturns && node.category == ValueCategory::Value) {
          consumeArray(branch.thenBlock);
        }
        const auto afterThen = initialized;
        initialized = before;
        const bool elseReturns = branch.elseBlock && check(branch.elseBlock);
        if (!elseReturns && branch.elseBlock &&
            node.category == ValueCategory::Value) {
          consumeArray(branch.elseBlock);
        }
        if (thenReturns) {
          // Only the alternative can reach the following operation.
        } else if (elseReturns) {
          initialized = afterThen;
        } else {
          std::set<size_t> joined;
          std::set_intersection(afterThen.begin(), afterThen.end(),
                                initialized.begin(), initialized.end(),
                                std::inserter(joined, joined.end()));
          initialized = std::move(joined);
        }
        if (node.category == ValueCategory::Value) {
          if (thenReturns || elseReturns ||
              (!scalar(program, node.type) &&
               !ownedAggregate(program, node.type)) ||
              !branch.elseBlock ||
              program.tree().node(branch.thenBlock).type != node.type ||
              program.tree().node(branch.elseBlock).type != node.type) {
            logAndThrowError(
                "Value branch requires matching scalar or fixed-array arms");
          }
        }
        if (carriesReferences(branch.thenBlock) ||
            carriesReferences(branch.elseBlock)) {
          auto origins = borrowedStorage[branch.thenBlock.index()];
          const auto& other = borrowedStorage[branch.elseBlock.index()];
          for (const auto& origin : other) {
            if (std::find(origins.begin(), origins.end(), origin) ==
                origins.end()) {
              origins.push_back(origin);
            }
          }
          borrowedStorage[id.index()] = std::move(origins);
        }
        return thenReturns && elseReturns;
      }
      case SemanticNodeKind::Match: {
        const auto& match = static_cast<const MatchNode&>(node);
        if (match.arms.empty() ||
            (!scalar(program, program.tree().node(match.value).type) &&
             !ownedAggregate(program, program.tree().node(match.value).type))) {
          logAndThrowError("Scalar match requires a discriminant and arms");
        }
        check(match.value);
        const bool consuming = program.transfersOwnership(match.value);
        if (consuming) {
          consumeArray(match.value);
        }
        const auto previouslyMatched = matchedStorage;
        if (!consuming &&
            hasEnumPayload(program, program.tree().node(match.value).type)) {
          if (const auto* load = dynamic_cast<const LoadNode*>(
                  &program.tree().node(match.value))) {
            for (const auto& origin :
                 selectedStorage.at(load->storage.index())) {
              if (origin.declaration) {
                matchedStorage.insert(origin.declaration.index());
              }
            }
          }
        }
        const bool bound = evaluatedValues.insert(match.value.index()).second;
        bool armReachable = true;
        StorageOrigins returnOrigins;
        const bool enclosingReachable = reachable;
        std::optional<std::set<size_t>> joined;
        /** Retain only storage initialized on every path reaching the join. */
        auto join = [&] {
          if (!joined) {
            joined = initialized;
          } else {
            std::set<size_t> common;
            std::set_intersection(joined->begin(), joined->end(),
                                  initialized.begin(), initialized.end(),
                                  std::inserter(common, common.end()));
            joined = std::move(common);
          }
        };
        for (const auto& arm : match.arms) {
          reachable = enclosingReachable && armReachable;
          if (arm.kind == PatternKind::Value) {
            if (!arm.test) {
              logAndThrowError(
                  "Scalar match requires a selected pattern comparison");
            }
            check(arm.test);
          } else if (arm.kind != PatternKind::Wildcard &&
                     arm.kind != PatternKind::Variant &&
                     arm.kind != PatternKind::Type) {
            logAndThrowError("Unsupported semantic match pattern");
          }
          const auto beforeBody = initialized;
          for (const auto& binding : arm.bindings) {
            if (!binding.declaration) {
              continue;
            }
            if (!scalar(program, binding.type) &&
                !ownedAggregate(program, binding.type) &&
                program.types().getTypeRecord(binding.type).kind !=
                    TypeKind::Reference) {
              logAndThrowError("Unsupported enum payload binding");
            }
            if (arm.kind == PatternKind::Type) {
              StorageOrigins origins;
              if (const auto* load = dynamic_cast<const LoadNode*>(
                      &program.tree().node(match.value))) {
                origins = selectedStorage.at(load->storage.index());
              } else if (auto found = borrowedStorage.find(match.value.index());
                         found != borrowedStorage.end()) {
                origins = found->second;
              }
              for (auto& origin : origins) {
                origin.payloadBorrow = true;
                origin.referenceAccess = true;
              }
              referenceTargets[binding.declaration.index()] = origins;
            } else if (containsReferences(program, binding.type) ||
                       (ownedAggregate(program, binding.type) &&
                        carriesReferences(match.value))) {
              const auto& origins = borrowedStorage.at(match.value.index());
              if (program.types().getTypeRecord(binding.type).kind ==
                  TypeKind::Reference) {
                referenceTargets[binding.declaration.index()] = origins;
                if (const auto* load = dynamic_cast<const LoadNode*>(
                        &program.tree().node(match.value))) {
                  const auto& holders =
                      selectedStorage.at(load->storage.index());
                  if (holders.size() == 1) {
                    for (auto& origin :
                         referenceTargets[binding.declaration.index()]) {
                      origin.accessOwner = holders.front().declaration;
                    }
                  }
                }
              } else {
                aggregateTargets[binding.declaration.index()] = origins;
              }
            }
            if (ownedAggregate(program, binding.type)) {
              if (!consuming) {
                if (const auto* load = dynamic_cast<const LoadNode*>(
                        &program.tree().node(match.value))) {
                  borrowedPayloadStorage[binding.declaration.index()] =
                      selectedStorage.at(load->storage.index());
                }
              }
            }
            initializeStorage({binding.declaration, {}});
            expiredStorage.erase(binding.declaration.index());
            localScopes[binding.declaration.index()] = scopeDepth + 1;
          }
          const bool exits = check(arm.body);
          const bool emptyScalarArm = scalar(program, node.type) &&
                                      program.tree().node(arm.body).category ==
                                          ValueCategory::Statement;
          if (!exits && !emptyScalarArm &&
              node.category == ValueCategory::Value &&
              (program.tree().node(arm.body).type != node.type ||
               program.tree().node(arm.body).category !=
                   ValueCategory::Value)) {
            logAndThrowError("Value match requires matching arm results");
          }
          if (!exits && node.category == ValueCategory::Value) {
            consumeArray(arm.body);
          }
          for (const auto& binding : arm.bindings) {
            if (binding.declaration) {
              initialized.erase(binding.declaration.index());
              borrowedPayloadStorage.erase(binding.declaration.index());
            }
          }
          if (armReachable && !exits) {
            join();
            if (carriesReferences(arm.body)) {
              const auto& origins = borrowedStorage.at(arm.body.index());
              for (const auto& origin : origins) {
                if (std::find(returnOrigins.begin(), returnOrigins.end(),
                              origin) == returnOrigins.end()) {
                  returnOrigins.push_back(origin);
                }
              }
            }
          }
          initialized = beforeBody;
          if (arm.kind == PatternKind::Wildcard) {
            armReachable = false;
          }
        }
        reachable = enclosingReachable;
        matchedStorage = previouslyMatched;
        if (armReachable && !match.coversAllValues) {
          if (ownedAggregate(program, node.type)) {
            logAndThrowError(
                "An owned array match requires an exhaustive result");
          }
          join();
        }
        if (joined) {
          initialized = *joined;
        }
        if (bound) {
          evaluatedValues.erase(match.value.index());
        }
        if (containsReferences(program, node.type) || !returnOrigins.empty()) {
          refreshLoans(returnOrigins);
          borrowedStorage[id.index()] = std::move(returnOrigins);
        }
        return !joined.has_value();
      }
      case SemanticNodeKind::Unsafe: {
        const auto& unsafe = static_cast<const UnsafeNode&>(node);
        if (node.type != program.tree().node(unsafe.body).type ||
            node.category != program.tree().node(unsafe.body).category) {
          logAndThrowError("Unsafe boundary must preserve its body result");
        }
        ++unsafeDepth;
        const bool returns = check(unsafe.body);
        --unsafeDepth;
        if (carriesReferences(unsafe.body)) {
          borrowedStorage[id.index()] = borrowedStorage.at(unsafe.body.index());
        }
        return returns;
      }
      case SemanticNodeKind::Block: {
        ++scopeDepth;
        if (node.category != ValueCategory::Value &&
            (node.category != ValueCategory::Statement ||
             program.types().getTypeRecord(node.type).kind != TypeKind::Void)) {
          logAndThrowError("Scalar block must be a value or a void statement");
        }
        const auto& operations = static_cast<const BlockNode&>(node).operations;
        if (node.category == ValueCategory::Value &&
            (operations.empty() ||
             program.tree().node(operations.back()).category !=
                 ValueCategory::Value ||
             program.tree().node(operations.back()).type != node.type)) {
          logAndThrowError("Value block requires a matching final value");
        }
        bool returns = false;
        const bool wasReachable = reachable;
        for (auto operation : static_cast<const BlockNode&>(node).operations) {
          reachable = wasReachable && !returns;
          // Check unreachable syntax too, matching semantic diagnostics before
          // emission.
          returns = check(operation) || returns;
        }
        reachable = wasReachable;
        if (!returns && function && program.getCallableBody(function) == id) {
          requireRestoredCaptures(id);
        }
        leaveScope();
        if (!operations.empty() && carriesReferences(operations.back())) {
          auto origins = borrowedStorage.at(operations.back().index());
          refreshLoans(origins);
          borrowedStorage[id.index()] = std::move(origins);
        }
        return returns;
      }
      default:
        logAndThrowError("Unsupported operation in scalar borrow checking");
    }
  }
};
}  // namespace

void BorrowChecker::check(
    const semantic_analysis::program::SemanticUnit& input) const {
  const auto* program = &input;
  const BorrowStorageSelection storageSelection(input);
  std::set<size_t> visited, initializedGlobals;
  for (auto assertion : program->targetAssertions()) {
    SemanticUnitChecker(*program, storageSelection, {}, visited)
        .check(assertion);
  }
  for (const auto& initialization : program->initializationOrder()) {
    const auto& record =
        program->declarations().getDefinedRecord<VariableDeclarationRecord>(
            initialization.declaration);
    const auto initializer =
        program->getGlobalInitializer(initialization.declaration);
    if (!initializer ||
        (initialization.operation && initialization.operation != initializer) ||
        initialization.isConst != record.isConst) {
      logAndThrowError(
          "Global initialization must retain its checked source operation");
    }
    initializedGlobals.insert(initialization.declaration.index());
    SemanticUnitChecker(*program, storageSelection, {}, visited,
                        initialization.declaration)
        .check(initializer);
  }
  for (auto id : program->declarations().ids()) {
    const auto& declaration = program->declarations().getDefinedRecord(id);
    /** Source binders describe generic syntax without runtime storage. */
    if (declaration.getKind() == DeclarationKind::TypeParameter) {
      continue;
    }
    if (declaration.getKind() == DeclarationKind::Parameter &&
        declaration.owner) {
      const auto* owner = dynamic_cast<const CallableDeclarationRecord*>(
          &program->declarations().getDefinedRecord(declaration.owner));
      if (owner && (owner->definition == DefinitionKind::Template ||
                    owner->variadicParameter == id)) {
        continue;
      }
    }
    if (declaration.getKind() == DeclarationKind::Function ||
        declaration.getKind() == DeclarationKind::Lambda) {
      const auto& function =
          program->declarations().getDefinedRecord<CallableDeclarationRecord>(
              id);
      if (function.definition == DefinitionKind::Template) {
        continue;
      }
      const auto& signature = program->types().getTypeRecord(function.type);
      if (function.definition == DefinitionKind::Contract) {
        continue;
      }
      const bool foreign = function.definition == DefinitionKind::Foreign;
      const bool imported = function.definition == DefinitionKind::Imported;
      if ((!foreign && !imported &&
           function.definition != DefinitionKind::Executable) ||
          (signature.kind != TypeKind::Function &&
           signature.kind != TypeKind::Lambda) ||
          (foreign && !signature.requiresUnsafe) ||
          (!foreign && signature.isCVariadic) ||
          (!scalar(*program, signature.result) &&
           (!ownedAggregate(*program, signature.result) &&
            !(program->types().getTypeRecord(signature.result).kind ==
                  TypeKind::Reference &&
              borrowable(
                  *program,
                  program->types().getTypeRecord(signature.result).element))) &&
           program->types().getTypeRecord(signature.result).kind !=
               TypeKind::Void) ||
          signature.parameters.size() != function.parameters.size()) {
        logAndThrowError("Unsupported function in scalar borrow checking");
      }
      for (size_t parameter = 0; parameter < signature.getCallOperandCount();
           ++parameter) {
        const auto type = signature.getCallOperandType(parameter);
        if (!scalar(*program, type) && !ownedAggregate(*program, type) &&
            !(program->types().getTypeRecord(type).kind ==
                  TypeKind::Reference &&
              borrowable(*program,
                         program->types().getTypeRecord(type).element))) {
          logAndThrowError("Unsupported checked function parameter");
        }
      }
      if (foreign || imported) {
        continue;
      }
      const bool returns =
          SemanticUnitChecker(*program, storageSelection, id, visited)
              .check(program->getCallableBody(id));
      if (!returns && program->types().getTypeRecord(signature.result).kind !=
                          TypeKind::Void) {
        logAndThrowError(
            "Scalar function can reach its end without returning a value");
      }
    } else if (declaration.getKind() == DeclarationKind::Alias) {
      // A type alias introduces no storage or runtime ownership.
    } else if (declaration.getKind() == DeclarationKind::Interface) {
      // Interface storage is borrowed; the concrete owner retains its cleanup.
    } else if (declaration.getKind() == DeclarationKind::Class) {
      if (declaration.definition == DefinitionKind::Template) {
        continue;
      }
      if (!ownedAggregate(*program, declaration.getType())) {
        logAndThrowError("Unsupported class ownership contract");
      }
    } else if (declaration.getKind() == DeclarationKind::Field) {
      if ((!scalar(*program, declaration.getType()) &&
           !ownedAggregate(*program, declaration.getType()) &&
           !(program->types().getTypeRecord(declaration.getType()).kind ==
                 TypeKind::Reference &&
             borrowable(*program, program->types()
                                      .getTypeRecord(declaration.getType())
                                      .element))) ||
          !declaration.owner ||
          (program->declarations()
                   .getDefinedRecord(declaration.owner)
                   .getKind() != DeclarationKind::Class &&
           program->declarations()
                   .getDefinedRecord(declaration.owner)
                   .getKind() != DeclarationKind::Interface)) {
        logAndThrowError("Unsupported class field ownership contract");
      }
    } else if (declaration.getKind() == DeclarationKind::Enum ||
               declaration.getKind() == DeclarationKind::Variant) {
      if (declaration.definition == DefinitionKind::Template) {
        continue;
      }
      if (!scalar(*program, declaration.getType()) &&
          !ownedAggregate(*program, declaration.getType())) {
        logAndThrowError(
            "Unsupported enum storage in semantic borrow checking");
      }
    } else if (declaration.getKind() == DeclarationKind::LifetimeParameter) {
      if (!declaration.owner ||
          (program->declarations()
                   .getDefinedRecord(declaration.owner)
                   .getKind() != DeclarationKind::Function &&
           program->declarations()
                   .getDefinedRecord(declaration.owner)
                   .getKind() != DeclarationKind::Lambda &&
           program->declarations()
                   .getDefinedRecord(declaration.owner)
                   .getKind() != DeclarationKind::Class &&
           program->declarations()
                   .getDefinedRecord(declaration.owner)
                   .getKind() != DeclarationKind::Interface)) {
        logAndThrowError(
            "A lifetime parameter must belong to a callable or class");
      }
    } else if (declaration.getKind() == DeclarationKind::Module) {
      if ((declaration.definition != DefinitionKind::Data &&
           declaration.definition != DefinitionKind::Imported) ||
          (declaration.owner &&
           program->declarations()
                   .getDefinedRecord(declaration.owner)
                   .getKind() != DeclarationKind::Module)) {
        logAndThrowError("Unsupported module in scalar borrow checking");
      }
    } else if (globalVariable(*program, id)) {
      if ((!scalar(*program, declaration.getType()) &&
           !ownedAggregate(*program, declaration.getType())) ||
          (declaration.definition != DefinitionKind::Imported &&
           declaration.definition != DefinitionKind::Foreign &&
           !initializedGlobals.contains(id.index()))) {
        logAndThrowError("Scalar global requires a selected initialization");
      }
    } else if ((declaration.getKind() != DeclarationKind::Variable &&
                declaration.getKind() != DeclarationKind::Parameter &&
                declaration.getKind() != DeclarationKind::Binding) ||
               (!scalar(*program, declaration.getType()) &&
                !ownedAggregate(*program, declaration.getType()) &&
                !(program->types().getTypeRecord(declaration.getType()).kind ==
                      TypeKind::Reference &&
                  borrowable(*program, program->types()
                                           .getTypeRecord(declaration.getType())
                                           .element))) ||
               !declaration.owner ||
               (program->declarations()
                        .getDefinedRecord(declaration.owner)
                        .getKind() != DeclarationKind::Function &&
                program->declarations()
                        .getDefinedRecord(declaration.owner)
                        .getKind() != DeclarationKind::Lambda)) {
      logAndThrowError("Unsupported declaration in scalar borrow checking");
    }
  }
  if (visited.size() != program->tree().size()) {
    for (auto id : program->tree().ids()) {
      if (!visited.contains(id.index())) {
        const auto& node = program->tree().node(id);
        const auto& span = program->source(node.origin.syntax);
        logAndThrowError(
            "Semantic unit contains an operation outside checked function "
            "bodies: " +
                std::to_string(static_cast<unsigned>(node.kind())),
            span);
      }
    }
  }
}
}  // namespace sun::borrow_checker
