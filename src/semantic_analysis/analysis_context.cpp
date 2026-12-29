/** @file Navigates session-owned scopes using context-local analysis state. */

#include "semantic_analysis/analysis_context.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ast/enum_definition_ast.h"
#include "intrinsics/declarations.h"
#include "semantic_analysis/access_checker.h"
#include "semantic_analysis/analysis_state.h"
#include "semantic_analysis/declaration_id.h"
#include "semantic_analysis/declaration_kind.h"
#include "semantic_analysis/declaration_registry.h"
#include "semantic_analysis/item_refs.h"
#include "semantic_analysis/lexical_scope.h"
#include "semantic_analysis/module_path.h"
#include "semantic_analysis/persistent_id.h"
#include "semantic_analysis/qualified_name.h"
#include "semantic_analysis/type_analysis/type_checking.h"
#include "support/error.h"
#include "types/class_type.h"
#include "types/interface_type.h"
#include "types/type.h"

using sun::semantic_analysis::DeclarationId;
using sun::semantic_analysis::QualifiedName;
using sun::types::ClassType;
using sun::types::InterfaceType;
using sun::types::TypePtr;

using sun::support::logAndThrowError;
using sun::support::SourceLocation;

/** Resolves declarations and checks the types and meaning of Sun programs. */
namespace sun::semantic_analysis {

using sun::semantic_analysis::fieldRef;
using sun::semantic_analysis::methodRef;
using sun::semantic_analysis::moduleRef;

// isLibraryScope() is provided by lexical_scope.h

AnalysisContext::AnalysisContext(
    std::shared_ptr<AnalysisState> state)
    : state_(std::move(state)),
      currentScope_(&state_->rootScope->getFileScope(0)) {
  registerBuiltinFunctions();
}

AnalysisContext::DeclarationScopeGuard::DeclarationScopeGuard(
    AnalysisContext& context, DeclarationId declaration)
    : scope_(context,
             context.state().getDeclarationDefinitionScope(declaration)),
      file_(context,
            context.getDeclarationSyntax(declaration)
                ? context.getDeclarationSyntax(declaration)->getSourceFileId()
                : 0) {}

void AnalysisContext::declareVariable(const std::string& name, TypePtr type,
                                      bool isParam, bool isConst,
                                      DeclarationId declarationId) {
  currentScope().declareVariable(*this, name, std::move(type), isParam, isConst,
                                 declarationId);
  if (declarationId &&
      !state().getDeclarationConstruction(declarationId).definitionScope) {
    state().registerDeclarationDefinitionScope(declarationId, &currentScope());
  }
}

std::optional<SourceLocation> AnalysisContext::currentLocation() const {
  if (locationStack_.empty()) {
    return std::nullopt;
  }
  return *locationStack_.back();
}

// -------------------------------------------------------------------
// Scope navigation
// -------------------------------------------------------------------

void AnalysisContext::enterTypeParamScope(
    const std::vector<std::string>& params, const std::vector<TypePtr>& args) {
  enterScope(ScopeType::Parameters);
  currentScope().declareTypeParameters(params, args);
}

void AnalysisContext::selectSourceFile(SourceFileId file) {
  const auto type = currentScope_->getType();
  if (type == ScopeType::Global || type == ScopeType::Module ||
      type == ScopeType::Import ||
      (type == ScopeType::File && currentScope_->parent &&
       (currentScope_->parent->getType() == ScopeType::Global ||
        currentScope_->parent->getType() == ScopeType::Import))) {
    if (currentScope_->getSourceFileId() != file) {
      currentScope_ = &currentScope_->getFileScope(file);
    }
  }
}

void AnalysisContext::enterScope(LexicalScope& scope) {
  if (scope.getType() == ScopeType::Global ||
      scope.getType() == ScopeType::Import) {
    currentScope_ = &scope.getFileScope(sourceFileId_);
  } else {
    currentScope_ = &scope;
  }
}

void AnalysisContext::enterScope(ScopeType type) {
  std::shared_ptr<LexicalScope> child;
  switch (type) {
    case ScopeType::Global:
      child = std::make_shared<GlobalScope>(declarationRegistry(), *types());
      break;
    case ScopeType::Module:
      logAndThrowError("Module fragments require a named module entry");
    case ScopeType::Import:
      child = std::make_shared<ImportScope>(declarationRegistry(), *types());
      break;
    case ScopeType::Function:
      child = std::make_shared<FunctionScope>(declarationRegistry(), *types());
      break;
    case ScopeType::Class:
      child = std::make_shared<ClassScope>(declarationRegistry(), *types());
      break;
    case ScopeType::Interface:
      child = std::make_shared<InterfaceScope>(declarationRegistry(), *types());
      break;
    case ScopeType::Block: {
      auto block =
          std::make_shared<BlockScope>(declarationRegistry(), *types());
      // Inherit unsafe context only for block scopes
      block->inUnsafeContext = currentScope_->inUnsafeContext;
      child = block;
      break;
    }
    case ScopeType::File:
      logAndThrowError("File scopes are created through getOrCreateFileScope");
    case ScopeType::Parameters:
      child = std::make_shared<ParameterScope>(declarationRegistry(), *types());
      break;
  }
  child->parent = &currentScope();
  child->parent->children.push_back(child);
  currentScope_ = child.get();
}

void AnalysisContext::enterModuleScope(const std::string& moduleName) {
  enterScope(currentScope().getModuleScope(moduleName));
}

void AnalysisContext::enterOrCreateModuleScope(const std::string& moduleName) {
  enterScope(currentScope().declareModule(moduleName));
}

void AnalysisContext::enterClassScope(const QualifiedName& className) {
  auto classScope =
      std::make_shared<ClassScope>(declarationRegistry(), *types());
  classScope->classBaseName = className.baseName;
  // Use the class's scope path directly
  classScope->scopePath = className.scopePath;
  classScope->scopePath.push_back(className.baseName);
  classScope->parent = &currentScope();
  classScope->parent->children.push_back(classScope);
  currentScope_ = classScope.get();
}

void AnalysisContext::enterInterfaceScope(const QualifiedName& interfaceName) {
  auto ifaceScope =
      std::make_shared<InterfaceScope>(declarationRegistry(), *types());
  ifaceScope->interfaceBaseName = interfaceName.baseName;
  // Use the interface's scope path directly
  ifaceScope->scopePath = interfaceName.scopePath;
  ifaceScope->scopePath.push_back(interfaceName.baseName);
  ifaceScope->parent = &currentScope();
  ifaceScope->parent->children.push_back(ifaceScope);
  currentScope_ = ifaceScope.get();
}

void AnalysisContext::enterFunctionScope(const std::string& funcSig,
                                         const QualifiedName& funcName,
                                         bool canThrow, TypePtr returnType,
                                         bool isGenericSpecialization) {
  auto funcScope =
      std::make_shared<FunctionScope>(declarationRegistry(), *types());
  funcScope->functionSignature = funcSig;
  funcScope->functionName = funcName;
  funcScope->functionCanThrow = canThrow;
  funcScope->isGenericSpecialization = isGenericSpecialization;
  funcScope->functionReturnType = std::move(returnType);
  funcScope->parent = &currentScope();

  // Nested declarations inherit the source spelling; IDs distinguish overloads.
  funcScope->scopePath = funcName.scopePath;
  if (!funcName.baseName.empty()) {
    funcScope->scopePath.push_back(funcName.baseName);
  }

  funcScope->parent->children.push_back(funcScope);
  currentScope_ = funcScope.get();
}

TypePtr AnalysisContext::currentFunctionReturnType() const {
  for (auto* s = currentScope_; s != nullptr; s = s->parent) {
    if (s->getType() == ScopeType::Function) {
      return static_cast<const FunctionScope*>(s)->functionReturnType;
    }
  }
  return nullptr;
}

void AnalysisContext::exitScope() {
  if (currentScope_->parent) {
    currentScope_ = currentScope_->parent;
  }
}

std::vector<std::string> AnalysisContext::getCurrentScopePath() const {
  // Walk up to find the nearest scope with a scopePath (Module or Import).
  for (auto* s = currentScope_; s != nullptr; s = s->parent) {
    if (!s->scopePath.empty()) {
      return s->scopePath;
    }
  }
  return {};
}

bool AnalysisContext::isInUnsafeBlock() const {
  return currentScope_ && currentScope_->inUnsafeContext;
}

void AnalysisContext::enterUnsafeBlock() {
  if (currentScope_) {
    currentScope_->unsafeBlockDepth++;
    currentScope_->inUnsafeContext = true;
  }
}

void AnalysisContext::exitUnsafeBlock() {
  if (currentScope_ && currentScope_->unsafeBlockDepth > 0) {
    currentScope_->unsafeBlockDepth--;
    if (currentScope_->unsafeBlockDepth == 0) {
      // Restore based on parent (if we inherited from parent, stay in unsafe)
      // For function/module/import scopes, parent's context doesn't matter
      currentScope_->inUnsafeContext =
          currentScope_->parent &&
          currentScope_->getType() == ScopeType::Block &&
          currentScope_->parent->inUnsafeContext;
    }
  }
}

bool AnalysisContext::isModuleName(const std::string& name) const {
  return currentScope_->isModuleName(name);
}

LexicalScope* AnalysisContext::lookupModuleScope(
    const std::string& dotPath) const {
  if (!currentScope_) {
    return nullptr;
  }
  return currentScope_->lookupModuleScope(dotPath);
}

std::vector<UsingStatementInfo> AnalysisContext::getActiveUsingStatements()
    const {
  return currentScope_->getActiveUsingStatements();
}

// -------------------------------------------------------------------
// Unified Symbol Lookup
// Library scopes ($hash$) are transparent - we look through them
// Throws on ambiguity (same name in multiple library scopes)
// -------------------------------------------------------------------

SymbolMatch AnalysisContext::findSymbolInModule(
    const std::string& modulePath, const std::string& name,
    SymbolKind filterKind, const std::vector<TypePtr>* argTypes) const {
  // Get visible module path for searching across all matching scopes
  std::string visiblePath =
      sun::semantic_analysis::displayModulePath(modulePath);

  // Access filtering: private symbols of other modules are skipped; if that
  // leaves nothing, the denial is reported instead of "unknown member".
  AccessFilter accessFilter(*this, *currentScope_);

  // Helper to search a single scope for all symbol types
  auto searchInScope = [&](LexicalScope* scope) -> std::optional<SymbolMatch> {
    std::string fullPath = QualifiedName::joinPath(scope->scopePath);
    std::string libHash;
    if (!scope->scopePath.empty() &&
        isLibraryHashSegment(scope->scopePath[0])) {
      libHash = scope->scopePath[0];
    }

    auto matchesFilter = [filterKind](SymbolKind kind) {
      return filterKind == SymbolKind::None || filterKind == kind;
    };

    // Check classes
    if (matchesFilter(SymbolKind::Class)) {
      if (const auto candidate = scope->findClass(name)) {
        SymbolMatch match;
        match.kind = SymbolKind::Class;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.classType = candidate;
        if (!accessFilter.admit(candidate)) {
          return std::nullopt;
        }
        return match;
      }
    }

    // Check generic classes
    if (matchesFilter(SymbolKind::GenericClass)) {
      if (const auto candidate = scope->findGenericClass(name)) {
        SymbolMatch match;
        match.kind = SymbolKind::GenericClass;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.genericClass = candidate;
        if (!accessFilter.admit(candidate)) {
          return std::nullopt;
        }
        return match;
      }
    }

    // Check interfaces
    if (matchesFilter(SymbolKind::Interface)) {
      if (const auto candidate = scope->findInterface(name)) {
        SymbolMatch match;
        match.kind = SymbolKind::Interface;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.interfaceType = candidate;
        if (!accessFilter.admit(candidate)) {
          return std::nullopt;
        }
        return match;
      }
    }

    // Check generic interfaces
    if (matchesFilter(SymbolKind::GenericInterface)) {
      if (const auto candidate = scope->findGenericInterface(name)) {
        SymbolMatch match;
        match.kind = SymbolKind::GenericInterface;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.genericInterface = candidate;
        if (!accessFilter.admit(candidate)) {
          return std::nullopt;
        }
        return match;
      }
    }

    // Check enums
    if (matchesFilter(SymbolKind::Enum)) {
      if (const auto candidate = scope->findEnum(name)) {
        SymbolMatch match;
        match.kind = SymbolKind::Enum;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.enumType = candidate;
        if (!accessFilter.admit(candidate)) {
          return std::nullopt;
        }
        return match;
      }
    }

    // Check functions
    if (matchesFilter(SymbolKind::Function)) {
      if (const auto overloads = scope->findFunctions(name);
          !overloads.empty()) {
        DeclarationId declaration;
        // When the caller knows the argument types, pick the overload that
        // actually matches rather than whichever was registered first.
        if (argTypes) {
          std::vector<FunctionArgumentType> lookupTypes;
          lookupTypes.reserve(argTypes->size());
          for (const auto& type : *argTypes) {
            lookupTypes.push_back({type, {}});
          }
          auto resolved = scope->lookupFunctionLocal(*this, name, lookupTypes,
                                                     &accessFilter);
          if (!resolved) {
            return std::nullopt;
          }
          declaration = *resolved;
        } else {
          for (const auto candidate : overloads) {
            if (accessFilter.admit(candidate)) {
              declaration = candidate;
              break;
            }
          }
          if (!declaration) {
            return std::nullopt;
          }
        }
        SymbolMatch match;
        match.kind = SymbolKind::Function;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.function = declaration;
        return match;
      }
    }

    // Check generic functions by source name.
    if (matchesFilter(SymbolKind::GenericFunction)) {
      if (const auto declaration = scope->findGenericFunction(name)) {
        SymbolMatch match;
        match.kind = SymbolKind::GenericFunction;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.genericFunction = declaration;
        if (!accessFilter.admit(declaration)) {
          return std::nullopt;
        }
        return match;
      }
    }

    // Check namespaced variables
    if (matchesFilter(SymbolKind::Variable)) {
      if (auto* variable = scope->findVariable(name)) {
        SymbolMatch match;
        match.kind = SymbolKind::Variable;
        match.name = name;
        match.modulePath = fullPath;
        match.libraryHash = libHash;
        match.variableInfo = variable;
        if (!accessFilter.admit(variable)) {
          return std::nullopt;
        }
        return match;
      }
    }

    return std::nullopt;
  };

  // An exact module identity must never search other versions by visible name.
  if (modulePath.starts_with("$")) {
    if (auto* scope = lookupModuleScope(modulePath)) {
      if (auto match = searchInScope(scope)) {
        return *match;
      }
    }
    accessFilter.finish();
    return {};
  }
  // Search ALL module scopes with the same visible name
  // This handles same-named modules in different import scopes
  // Track all matches to detect version conflicts (same symbol in multiple
  // scopes)
  std::vector<SymbolMatch> allMatches;
  if (!visiblePath.empty()) {
    auto allScopes = currentScope_->collectModuleScopes(visiblePath);
    for (auto* scope : allScopes) {
      if (auto match = searchInScope(scope)) {
        allMatches.push_back(*match);
      }
    }
  }

  // Also check the specific full path (for direct lookups)
  std::string fullPath = getFullModulePath(modulePath);
  LexicalScope* modScope = lookupModuleScope(fullPath);
  if (modScope) {
    if (auto match = searchInScope(modScope)) {
      // Only add if not already found (avoid duplicate from same scope)
      bool alreadyFound = false;
      for (const auto& m : allMatches) {
        if (m.modulePath == match->modulePath) {
          alreadyFound = true;
          break;
        }
      }
      if (!alreadyFound) {
        allMatches.push_back(*match);
      }
    }
  }

  // Check for ambiguity: same symbol found in multiple different scopes
  if (allMatches.size() > 1) {
    std::string paths;
    for (const auto& m : allMatches) {
      if (!paths.empty()) {
        paths += " or ";
      }
      paths += sun::semantic_analysis::displayModulePath(m.modulePath);
    }
    logAndThrowError("Ambiguous reference to '" + visiblePath + "." + name +
                     "'. Could be: " + paths);
  }

  // Return single match if found
  if (allMatches.size() == 1) {
    return allMatches[0];
  }

  accessFilter.finish();
  return SymbolMatch{};
}

// -------------------------------------------------------------------
// Variable management
// -------------------------------------------------------------------

// -------------------------------------------------------------------
// Type narrowing (from _is<T> type guards)
// -------------------------------------------------------------------

void AnalysisContext::narrowVariable(const std::string& varName,
                                     TypePtr narrowedType) {
  currentScope_->narrowedTypes[varName] = std::move(narrowedType);
}

TypePtr AnalysisContext::getNarrowedType(const std::string& varName,
                                         TypePtr originalType) const {
  // Search from innermost to outermost scope
  for (auto* s = currentScope_; s != nullptr; s = s->parent) {
    auto found = s->narrowedTypes.find(varName);
    if (found != s->narrowedTypes.end()) {
      return type_analysis::moreSpecificNarrowing(originalType, found->second);
    }
  }
  return nullptr;
}

// -------------------------------------------------------------------
// Function registration
// -------------------------------------------------------------------

DeclarationId AnalysisContext::lookupGenericFunction(
    const std::string& name) const {
  return currentScope_->lookupGenericFunction(*this, name);
}

std::vector<DeclarationId> AnalysisContext::getAllFunctions(
    const std::string& name) const {
  return currentScope_->getAllFunctions(*this, name);
}

std::optional<DeclarationId> AnalysisContext::lookupFunction(
    const std::string& name, const std::vector<FunctionArgumentType>& argTypes,
    std::optional<SourceLocation> loc) const {
  return currentScope_->lookupFunction(*this, name, argTypes, loc);
}

// -------------------------------------------------------------------
// Builtin function registration
// -------------------------------------------------------------------

CallableInputs AnalysisContext::readCallable(DeclarationId id) const {
  auto signature = state().getCallableSignature(id);
  const auto owner = declarationRegistry().getDeclarationRecord(id).owner;
  if (owner &&
      declarationRegistry().getSourceKind(owner) == DeclarationKind::Class) {
    signature.paramTypes.insert(signature.paramTypes.begin(),
                                types()->getClass(owner));
  }
  return signature;
}

void AnalysisContext::registerBuiltinFunctions() {
  for (const auto* proto : sun::intrinsics::intrinsicDeclarations()) {
    if (declarationRegistry().getDeclarationId(*proto)) {
      continue;
    }
    const auto declaration = declarationRegistry().registerDeclaration(
        DeclarationKind::Function, proto->getName());
    declarationRegistry().setDeclarationId(*proto, declaration);
    state().declarations[declaration].intrinsicPrototype = proto;
    state().registerDeclarationDefinitionScope(declaration, &currentScope());
    expressionFacts().setName(*proto, QualifiedName({}, proto->getName()));
    if (proto->isGeneric()) {
      currentScope().declareGenericFunction(proto->getName(), declaration);
    } else {
      std::vector<TypePtr> parameters;
      for (const auto& [name, annotation] : proto->getArgs()) {
        parameters.push_back(sun::intrinsics::intrinsicType(annotation));
      }
      state().setCallableParamTypes(declaration, std::move(parameters));
      state().setCallableReturnType(
          declaration, sun::intrinsics::intrinsicType(*proto->getReturnType()));
      currentScope().declareFunction(*this, proto->getName(), declaration);
    }
  }
}

// -------------------------------------------------------------------
// Namespace-qualified symbols (separate from scope-based lookup)
// -------------------------------------------------------------------

VariableInfo* AnalysisContext::lookupVariable(const std::string& name) {
  return currentScope().lookupVariable(name, currentLocation());
}

VariableInfo* AnalysisContext::lookupQualifiedVariable(
    const std::string& qualifiedName) {
  return lookupVariable(qualifiedName);
}

// Helper: Get the full module path including library scope hashes
// e.g., "b" -> "$hash$.b" if b is inside a library scope
std::string AnalysisContext::getFullModulePath(
    const std::string& visiblePath) const {
  if (auto* scope = lookupModuleScope(visiblePath)) {
    return QualifiedName(scope->scopePath, "").scopePathString();
  }
  return visiblePath;
}

DeclarationId AnalysisContext::lookupQualifiedFunction(
    const std::string& qualifiedName) const {
  return currentScope_->lookupQualifiedFunction(*this, qualifiedName);
}

QualifiedName AnalysisContext::resolveNameWithUsings(
    const std::string& name) const {
  return currentScope_->resolveNameWithUsings(*this, name);
}

void AnalysisContext::addUsingStatement(const UsingStatementInfo& statement) {
  // Skip if already present (idempotent for Pass 1 + Pass 2 double-processing)
  for (const auto& existing : currentScope().usingStatements) {
    if (existing.namespacePath == statement.namespacePath &&
        existing.target == statement.target) {
      return;
    }
  }
  currentScope().usingStatements.push_back(statement);
}

void AnalysisContext::addUsingBinding(const UsingBinding& binding) {
  // Skip if already present (idempotent for Pass 1 + Pass 2 double-processing)
  for (const auto& existing : currentScope().usingBindings) {
    if (existing.sourceScope == binding.sourceScope &&
        existing.isWildcard == binding.isWildcard &&
        existing.localName == binding.localName &&
        existing.sourceName == binding.sourceName) {
      return;
    }
  }
  currentScope().usingBindings.push_back(binding);
}

std::shared_ptr<ClassType> AnalysisContext::lookupClass(
    const std::string& name) const {
  return currentScope_->lookupClass(*this, name);
}

void AnalysisContext::setCurrentClass(std::shared_ptr<ClassType> classType) {
  currentClass_ = std::move(classType);
}

std::shared_ptr<ClassType> AnalysisContext::getCurrentClass() const {
  return currentClass_;
}

DeclarationId AnalysisContext::lookupGenericClass(
    const std::string& name) const {
  return currentScope_->lookupGenericClass(*this, name);
}

DeclarationId AnalysisContext::lookupGenericClass(DeclarationId id) const {
  return state_->declarationRegistry.isNominalTemplate(id,
                                                       DeclarationKind::Class)
             ? id
             : DeclarationId{};
}

DeclarationId AnalysisContext::lookupGenericInterface(DeclarationId id) const {
  return state_->declarationRegistry.isNominalTemplate(
             id, DeclarationKind::Interface)
             ? id
             : DeclarationId{};
}

DeclarationId AnalysisContext::lookupGenericEnum(DeclarationId id) const {
  return state_->declarationRegistry.isNominalTemplate(id,
                                                       DeclarationKind::Enum)
             ? id
             : DeclarationId{};
}

TypePtr AnalysisContext::findTypeParameter(const std::string& name) const {
  // Search from innermost to outermost scope
  for (auto* s = currentScope_; s != nullptr; s = s->parent) {
    auto found = s->typeParameters.find(name);
    if (found != s->typeParameters.end()) {
      return found->second;
    }
  }
  return nullptr;
}

TypePtr AnalysisContext::findTypeAlias(const std::string& name) const {
  // Search from innermost to outermost scope
  for (auto* s = currentScope_; s != nullptr; s = s->parent) {
    if (const auto id = s->findTypeAliasDeclaration(name)) {
      const auto found = state().preparedTypeDeclarations.find(id);
      return found == state().preparedTypeDeclarations.end() ? nullptr
                                                             : found->second;
    }
  }
  return nullptr;
}

std::shared_ptr<InterfaceType> AnalysisContext::lookupInterface(
    const std::string& name) const {
  return currentScope_->lookupInterface(*this, name);
}

DeclarationId AnalysisContext::lookupGenericInterface(
    const std::string& name) const {
  return currentScope_->lookupGenericInterface(*this, name);
}

std::shared_ptr<sun::types::EnumType> AnalysisContext::lookupEnum(
    const std::string& name) const {
  return currentScope_->lookupEnum(*this, name);
}

DeclarationId AnalysisContext::lookupGenericEnum(
    const std::string& name) const {
  return currentScope_->lookupGenericEnum(*this, name);
}

DeclarationId AnalysisContext::currentModuleId() const {
  return currentScope_->getEnclosingModuleId();
}

void AnalysisContext::denyAccess(
    const sun::semantic_analysis::ItemRef& item) const {
  auto loc = currentLocation();
  sun::support::logSemanticError(
      sun::semantic_analysis::denialMessage(item, declarationRegistry()), loc);
}

const sun::types::ClassField* AnalysisContext::accessibleField(
    const ClassType& cls, const std::string& name,
    const SourceLocation& loc) const {
  const auto* f = cls.getField(name);
  if (f) {
    requireAccessible(fieldRef(cls, *f), loc);
  }
  return f;
}

const sun::types::ClassMethod* AnalysisContext::accessibleMethod(
    const ClassType& cls, const std::string& name,
    const SourceLocation& loc) const {
  const auto* m = cls.getMethod(name);
  if (m) {
    requireAccessible(methodRef(cls, *m), loc);
  }
  return m;
}

const sun::types::ClassMethod* AnalysisContext::accessibleMethodForArgs(
    const ClassType& cls, const std::string& name,
    const std::vector<TypePtr>& argTypes, const SourceLocation& loc) const {
  const auto* m = cls.getMethodForArgs(name, argTypes);
  if (m) {
    requireAccessible(methodRef(cls, *m), loc);
  }
  return m;
}

const sun::types::InterfaceField* AnalysisContext::accessibleField(
    const InterfaceType& iface, const std::string& name,
    const SourceLocation& loc) const {
  const auto* f = iface.getField(name);
  if (f) {
    requireAccessible(fieldRef(iface, *f), loc);
  }
  return f;
}

const sun::types::InterfaceMethod* AnalysisContext::accessibleMethod(
    const InterfaceType& iface, const std::string& name,
    const SourceLocation& loc) const {
  const auto* m = iface.getMethod(name);
  if (m) {
    requireAccessible(methodRef(iface, *m), loc);
  }
  return m;
}

void AnalysisContext::requireModuleAccessible(const LexicalScope& moduleScope,
                                              const SourceLocation& loc) const {
  for (auto* s = &moduleScope; s && s->getType() == ScopeType::Module;
       s = s->parent) {
    if (isLibraryScope(s->scopeName)) {
      continue;  // bundle boundary, not a module
    }
    requireAccessible(moduleRef(static_cast<const ModuleScope&>(*s)), loc);
  }
}

LexicalScope* AnalysisContext::lookupModuleScope(DeclarationId id) const {
  if (!id) {
    logAndThrowError(
        "Imported module identity is missing; import the required exact "
        "bundle");
  }
  if (state_->declarationRegistry.getSourceKind(id) !=
      DeclarationKind::Module) {
    logAndThrowError(
        "Imported module reference has the wrong declaration kind");
  }
  auto* result =
      state_->rootScope->findModuleFragment(id, currentScope_->getSourceFileId());
  if (!result) {
    logAndThrowError("Imported module declaration has no registered fragment");
  }
  return result;
}

DeclarationId AnalysisContext::requireDeclaration(
    const sun::semantic_analysis::PersistentDeclarationId& key,
    const std::string& exporter,
    std::optional<sun::types::Type::Kind> expectedKind,
    const std::string& displayName) const {
  auto id = state_->declarationRegistry.findDeclarationByPersistentId(key);
  bool wrongKind = false;
  if (id) {
    auto kind = state_->declarationRegistry.getSourceKind(id);
    auto actual =
        kind == DeclarationKind::Class       ? sun::types::Type::Kind::Class
        : kind == DeclarationKind::Interface ? sun::types::Type::Kind::Interface
        : kind == DeclarationKind::Enum      ? sun::types::Type::Kind::Enum
                                             : sun::types::Type::Kind::Void;
    wrongKind = actual == sun::types::Type::Kind::Void ||
                (expectedKind && actual != *expectedKind);
    if (!wrongKind) {
      return id;
    }
  }
  std::string message = "moon exact dependency: ";
  if (!exporter.empty()) {
    message += "library '" + exporter + "' ";
  }
  message += "requires declaration '" + displayName + "' with identity " +
             key.encoding();
  if (wrongKind) {
    message += " (declaration has the wrong type kind)";
  }
  if (!id) {
    const auto& table = state_->declarationRegistry;
    for (auto id : table.getDeclarationIds()) {
      const auto& candidate = table.getDeclarationRecord(id);
      if (table.getPersistentId(id) &&
          (candidate.name == displayName ||
           displayName.ends_with("." + candidate.name)) &&
          !(*table.getPersistentId(id) == key)) {
        message += " (conflicting bundle supplied)";
        break;
      }
    }
  }
  logAndThrowError(message + ". Explicitly import the required exact bundle.",
                   currentLocation());
}

}  // namespace sun::semantic_analysis
