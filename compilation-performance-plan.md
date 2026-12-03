# Reduce Sun compilation time

Remaining implementation plan for parallel compilation units and profiling LLVM
passes inside Sun. Follow `AGENTS.md` when implementing.
This plan does not change language semantics, ownership checks, or runtime safety.

## Evidence and scope

The November 30, 2026 investigation used Sun dev `113d32928b79`, Clang/LLVM 20,
and the default `sun_benchmarks` compilation workloads on a Ryzen 9 7950X.
The baseline contains 256 modules and 8,192 concrete transforms. The generics
workload contains 2,048 specializations. These are synthetic applications;
include real Sun programs before making compiler defaults depend on the results.

One optimized baseline diagnostic build took 12.44 seconds:

| Measured stage | Seconds |
|---|---:|
| Parsing | 0.12 |
| Semantic analysis | 0.69 |
| Borrow checking | 0.05 |
| LLVM IR generation | 0.24 |
| LLVM optimization | 5.45 |
| Other instrumented stages | 0.16 |
| Work outside the existing timers | 5.73 |

The last row is a residual, not a measurement of machine-code generation.
It includes object emission and processing, native linking, startup, and cleanup.
A separate process trace measured the native link driver at about 0.065 seconds.
Sun used approximately one CPU with either one or eight CPUs available.
Rust took 1.67 seconds with its default code-generation units and 6.11 seconds
with one unit. Changing unit count changes optimization scope as well as
parallelism; these results do not establish an expected Sun speedup.

The existing compiler parses files sequentially, merges their syntax trees,
optimizes one LLVM module, and emits one object. Standalone LLVM experiments
suggest expensive optimization and instruction selection, but are not exact
profiles of Sun's pipeline. In particular, `--emit-llvm` uses object mode and
does not perform the executable's internalization and unreachable-code pruning.

Local evidence is retained under
`../../build/sun_benchmarks/profile/`, including `findings.json`, stage logs,
resource measurements, process traces, and exploratory LLVM pass timings.
These paths are investigation artifacts, not repository dependencies.

## Delivery order

Implement item 3 next to establish exact pass costs, then use that evidence to guide item 2 and
later optimization tuning. Keep these as separate, reviewable changes;
instrumentation should land independently of changes to generated code or
compilation defaults.

## 2. Split optimization and machine-code generation into parallel units

### Design and prototype

Keep parsing, semantic analysis, and borrow checking unchanged initially.
Prototype partitioning after complete IR generation and library resolution,
before expensive per-unit optimization. Establish which whole-program operations
must run before partitioning, including reachability analysis and symbol ownership.
Do not attempt concurrent mutation of the existing shared LLVM module.

Use a deterministic partition plan informed by module ownership, estimated IR
size, and the call graph. Start with source modules as a grouping hint, but keep
closely connected functions together and avoid making one tiny unit per file.
Document which opportunities for cross-unit inlining and optimization are lost.

Audit and specify ownership for:

- Functions, generic specializations, globals, constants, aliases, and vtables.
- Static initialization and destruction, including ordering requirements.
- Imported `.moon` definitions, native archives, and reachable library functions.
- Exception-runtime storage, exception identity, source-location tables, and
  unwind metadata.
- Public symbols, internal symbols referenced across partitions, and duplicate
  definitions eligible for linker coalescing.

Every definition must have a deliberate owner or a valid duplication rule.
Preserve externally visible symbol identities and ensure that symbols exposed
between units do not accidentally change the public ABI.

Give each worker its own LLVM context, module, analysis managers, target machine,
diagnostics, and temporary output paths. Evaluate bitcode serialization as an
isolation boundary and include its time and memory costs in the results.
Optimize each unit and emit its object in the worker, then link the objects once.
Handle source indexing for every object and ensure exception-runtime storage is
defined exactly once in the final executable.

Introduce experimental controls for unit count and worker count separately.
Keep the current pipeline as the default until validation supports changing it.
Respect CPU affinity, CPU quotas, and a memory-aware concurrency limit; coordinate
with outer package-build scheduling to avoid multiplying worker counts. A single
unit must remain a supported comparison and fallback. Report effective unit and
worker counts in timing output.

Start with native executables. Keep JIT, object-only, and `.moon` compilation on
their existing paths until their output contracts and cache behavior have been
explicitly designed and tested. Include partition settings in build identities
when they affect generated artifacts. Cross-build incremental unit caching is
a later project, not a prerequisite for measuring parallel clean builds.

### Validation and decision criteria

- Run one fixed partition layout with 1, 2, 4, and 8 workers to isolate scheduling
  gains. Separately vary unit count with one worker to measure changes in
  optimization scope. Preserve a comparison against the original pipeline.
- Measure clean-build wall time, total CPU time, peak memory, partitioning and
  serialization time, object sizes, final executable size, and runtime performance.
- Test cross-unit recursion, specialization reuse, interfaces, global initialization,
  exceptions and stack traces, foreign calls, and imported libraries. Check symbol
  ownership and reproducible partition assignment.
- Run baseline and generics compilation benchmarks at both optimization levels,
  the runtime suite, and representative real projects such as the benchmark
  runner and headless `sun_ui` libraries.
- Use repeated interleaved runs without overlapping compiler builds or tests.
  Report medians and sample ranges. Do not count a speedup obtained by omitting
  work, weakening correctness, or silently changing the requested profile.
- Require repeatable wall-time improvements beyond run-to-run variation and
  acceptable measured memory, code-size, and runtime tradeoffs before proposing
  a default change. Record those tradeoffs and the chosen limits explicitly.

Deliverable: an opt-in prototype and a measured recommendation on partitioning,
worker limits, and whether the approach should become the default.

## 3. Profile LLVM passes inside Sun

### Implementation

Add opt-in pass profiling to the actual compiler pipeline rather than relying
on exported IR replays. Build on the existing `PassInstrumentationCallbacks`
and `StandardInstrumentations` in `include/codegen/codegen.h`. Cover the legacy
machine-code pass manager in `include/driver/compiler.h` as well as the new
pass manager used for IR optimization.

Record pass identity, invocation count, total elapsed time, and the most expensive
individual invocations. Distinguish module, function, loop, and machine-code
passes. Preserve nesting so analysis time and enclosing pass time are not counted
twice. Include compilation-unit and worker identity for the parallel prototype.
Bound detailed output and make expensive IR-size collection a separate option.

Profile executable pruning and internalization, the exact configured O3 pipeline,
Sun's target-library settings, exception preparation, and the actual target
machine. Audit any LLVM global timer configuration for interference between
concurrent jobs. Keep profiling disabled by default and emit partial diagnostics
when a build fails.

### Investigation and validation

- Verify pass ordering and generated-program behavior are unchanged by profiling.
  Measure profiling overhead before interpreting small differences.
- Collect exact profiles for baseline and generics workloads at O0 and default
  optimization. Add real programs and both cold application outputs and cache hits.
- Investigate instruction combining, inlining, scalar replacement, vectorization,
  instruction selection, and register allocation according to measured cost.
  The standalone replay's expensive passes are leads, not confirmed Sun bottlenecks.
- For the largest costs, examine IR growth, repeated work, function size, and
  opportunities to emit simpler IR. Measure source-location metadata processing
  without discarding information required for exception diagnostics.
- Try one change at a time. Compare compile time, memory, executable size, runtime
  performance, and correctness. Do not remove safety checks or disable expensive
  passes globally merely because one synthetic workload spends time in them.
- Use the same profiling support to explain improvements or regressions in the
  parallel prototype, including duplicated analyses and lost optimization scope.

Deliverable: exact in-process pass profiles, a ranked list of measured bottlenecks,
and small, separately validated proposals for reducing their cost.

## Verification workflow

Keep investigation artifacts under the workspace `build` directory and temporary
inputs under workspace `tmp`. Preserve the generated benchmark inputs so runs
compare the same application. Record compiler revisions, commands, CPU affinity,
effective worker counts, optimization settings, and toolchain versions.

Build and test the compiler according to `AGENTS.md`, limiting compiler builds
and tests to at most half the available cores. Run performance measurements only
after those commands finish. The benchmark's separately authorized eight-CPU
budget does not change the compiler-development build limit.

Use focused tests for each implementation change, then the relevant compiler,
ABI, exception, build-system, and benchmark checks before broader testing. Report
unresolved timing gaps and unsupported modes explicitly. No performance threshold
should be enforced on variable hosted CI hardware during this investigation.
