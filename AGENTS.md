# Agent Development Guide

A file for guiding coding agents.

## Commands

- Never use git commands except readonly ones like `git status` and `git diff`.
- Run all commands from the workspace root. Create any temp files in `${workspaceRoot}/tmp`.
- `sun fmt` for formating sun source files
- Build: `cmake --build build -j$(($(nproc)/2))`. Never use all cores; a full-speed build exhausts the machine's memory.
- Tests: `SUN_PATH=$PWD ctest --test-dir build -j$(($(nproc)/2))` runs the whole suite in parallel. Do not run `build/tests/sun_tests` directly except with `--gtest_filter=...` for a few tests; on its own it runs everything serially.

## Sun Language Conventions

- Sun DOES NOT ALLOW IMPLICIT COPIES.
- Sun DOES NOT HAVE MACROS
- Sun minimizes and discourages alternative syntaxes that do the same thing.
- Sun avoids hidden memory allocations
- Sun is a memory-safe language that guaruntees the absense of undefined behavior outside of `unsafe` blocks
- Usage of `unsafe` blocks is highly discouraged

## Compiler Conventions

- Errors: `logError()` / `logAndThrowError()` for compilation errors.

## Analysis and Semantic Output Boundary

- The driver owns the phase sequence: run semantic analysis, obtain explicit
  checked results, then invoke `SemanticUnitBuilder` to construct a `SemanticUnit`.
  Apply this sequence per logical module; do not require a whole-program barrier
  between module analysis and module construction.
- Analysis owns resolving and publishing declaration records, types, lifetime
  requirements, captures, overload selections, and conversion decisions.
- The builder consumes checked results and retains independent output copies. It
  must not resolve source names or annotations, prepare missing declarations,
  modify shared declaration contracts, or invoke analysis.
- The builder input is a read-only `ProgramAnalysisResult`, never a mutable
  `AnalysisContext`. `SemanticAnalyzer` must neither own nor call a builder.
  Retain explicit checking decisions, not deferred builder callbacks.
- Declaration preparation belongs to analysis, including named functions,
  intrinsics, lambdas, nominal types, variables, bindings, and generated storage.
  Construction adds body operations, source mappings, and export environments to
  private output records. Missing analysis data is an error, not permission to
  resolve or prepare it in the builder.
- Constant evaluation consumes checked ASTs and analysis facts. Checking a
  prerequisite body must not require constructing semantic output.

## Naming Conventions

- Use names that describe their purpose or contents, including private helpers and variables. Method names should typically start with a verb; prefer `getDeclarationRecord()` over `get()`. Avoid unnecessary abbreviations; preserve names required by external interfaces.
- Boolean methods should start with `is`, `has`, `can`, or a similar predicate.

## Class Member Order

- In semantic analysis, order class members: public fields, private fields, public methods, then private methods.

## Code Comments (all code, including .sun files)

- All code comments should be written in clear, unambiguous plain English, describing how the code works and its purpose.
- All code comments should be written for a general audience of software engineers.
- For non-trivial functions and types, start the documentation comment with a brief summary of what the function does or what the type represents. Follow it with a minimal, concrete example. For functions, then describe each parameter in declaration order and finish with the return value, when applicable. Use `@param` and `@return` in documentation blocks or the language's native equivalents.
- Comments should be concise and to the point.
- Every namespace, function, and type definition must have a documentation comment describing what it does or what it is for. This applies to all first-party source code, including C++ and `.sun` files, regardless of visibility.
- Use `/** ... */` blocks in C++, Sun, and JavaScript/TypeScript. Use the language's native equivalent elsewhere, such as Python docstrings or a shell comment block.
- Cover private and internal helpers, methods, constructors, destructors, anonymous namespaces, classes, structs, interfaces, enums, and type aliases, as well as public APIs. Document modules too.
- Put the comment immediately before the declaration or definition it documents. For a function declared in a header and implemented separately, document the declaration; add implementation comments when they explain details beyond that contract.
- Explain the purpose or behavior instead of merely restating the symbol name. Mention ownership, side effects, constraints, or failure behavior when needed to understand correct use.
- Preserve useful existing documentation and keep it accurate when changing code. Do not edit generated code or third-party dependencies to add comments.
- Do not hard-code numeric values that are subject to change in comments.

## Commit messages

- Use `<scope>: <imperative description>`.
- Scopes make history searchable by subsystem. Use a specific, established area such as `driver`, not a work type such as `fix` or `refactor`; supporting edits need not broaden it.
- Avoid umbrella scopes such as `compiler`, `core`, or `misc`. Use `code quality` for cleanup across subsystems, such as making header dependencies explicit and removing unused includes or using declarations, rather than a mechanical scope such as `includes`.
- Use a short subject accurately describing the main staged change. For large commits, add a blank line and concise bullets for key changes; otherwise, add a body only for essential context.
- Do not add AI attribution to commits or PRs (no Co-Authored-By, Generated-with, tool names, or session links).

## Testing

- Unit tests should test one specific thing at a time
- Avoid creating redundant tests

## Planning

- Write plains in plain english, avoiding unnecessary jargon and abreviations.
- Use simple, concrete examples in explanations when it makes sense to do so.

## Issues and PR Guidelinese

- Never create PRs or issues unless specifically asked by the user.

## Roadmap

- Roadmap items that are entirely completed should be removed from the roadmap doc.
