# Reduce Sun compilation time

Remaining investigation and implementation plan for reducing compilation time.
The parallel native backend prototype is implemented; its acceptance work and
in-process LLVM pass profiling are not complete. Follow `AGENTS.md` when implementing.
This plan does not change language semantics, ownership checks, or runtime safety.

## Current priority after stage decoupling

Re-profile the current compiler before extending partitioning. The published
semantic unit separates analysis from borrow checking and code generation, but
those stages still run sequentially. Native workers start only after combined
LLVM IR generation, import linking, pruning, partitioning, and import planning.

Use the December 18, 2026 investigation in
[compilation-performance-profile.md](compilation-performance-profile.md) as the
evidence base. It records the pre-fix Release baseline and controlled follow-ups
for the declaration-index optimization, using fixed inputs and library artifacts.
Use those follow-ups for post-fix timings. Keep the older measurements below as
historical evidence, not current timings.

Prioritize the remaining serial partition preparation: whole-module cloning,
bitcode round trips, and ThinLTO import planning. Keep measurement instrumentation
separate from optimization changes and validate each optimization against the
same inputs and ownership checks.

The declaration-index fix reduced optimized baseline borrow checking from 4.247
to 0.141 seconds and total compilation from 11.831 to 7.675 seconds in a controlled
before/after comparison. See the profile's storage-index follow-up for the exact
method and results. The original partition-preparation measurements (about 2.42
seconds, including 1.18 seconds of ThinLTO import planning) identify the next
candidate; recheck those costs on the fixed compiler before changing that path.

## Evidence and scope

The November 30, 2026 investigation used Sun dev `113d32928b79`, Clang/LLVM 20,
and the default `sun_benchmarks` compilation workloads on a Ryzen 9 7950X.
The baseline contains 256 modules and 8,192 concrete transforms. The generics
workload contains 2,048 specializations. These are synthetic applications;
include real Sun programs before making compiler defaults depend on the results.

One optimized baseline diagnostic build took 12.44 seconds:

| Measured stage | Seconds |
| --- | ---: |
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

Refresh stage timings and investigate the largest current costs first. The
prototype described in item 2 already exists; its remaining acceptance work is
listed separately below. Keep item 3's
detailed LLVM pass profiling as independent follow-up work, not a prerequisite
for the partitioning investigation. Keep instrumentation and changes to generated
code or compilation defaults as separate, reviewable changes.

## 2. Split optimization and machine-code generation into parallel units

### Design and prototype

Keep parsing, semantic analysis, and borrow checking unchanged initially.
Generate one combined LLVM module, resolve imported definitions, finalize debug
information and the native entry point, and remove unreachable code before
partitioning. Partition before expensive per-unit optimization. Establish symbol
ownership and audit any other whole-program operations that must run before the
split. Do not attempt concurrent mutation of the existing shared LLVM module.

Use Sun modules as the starting ownership and grouping boundary, without requiring
one LLVM module per Sun module. Make assignments deterministic using source-module
ownership, estimated IR size, and the call graph:

- Combine small modules to limit optimization, serialization, and object-file
  overhead.
- Keep closely connected functions together where practical to preserve inlining
  opportunities, including calls between application and library code.
- Consider splitting large modules when necessary to balance work across units.

Each resulting compilation unit becomes an independent LLVM module for
optimization and object emission. Document which opportunities for cross-unit
inlining and optimization are lost. Defer generating separate LLVM modules
directly from source until the prototype demonstrates sufficient benefit.

### How `.moon` libraries participate

Treat a `.moon` library as a distribution boundary, not a mandatory compilation-unit
boundary. Preserve the executable-build sequence: register available library
definitions, generate application IR, link needed imported definitions into the
combined module, and remove unreachable code. Partition the remaining application
and library definitions together.

A small library may share a unit with application callers; a large library may
span several units. Give imported definitions and application-created
specializations of library generics explicit owners. Preserve native archives as
native linker inputs rather than treating them as LLVM definitions to partition.

Audit whether source-module ownership survives `.moon` serialization and import.
Reuse existing information where reliable. If it is insufficient, specify the
minimum ownership metadata and compatibility requirements before implementation.
Keep `.moon` generation and its format unchanged unless that audit establishes a
necessary metadata addition.

### Ownership and worker execution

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
On this experimental branch, use parallel native compilation by default and
retain one unit as the original-pipeline comparison and fallback.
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
- Cover application calls into library functions in other units, library generic
  specializations reused across application modules, and initialization order and
  exception identity across application and library units. Verify deterministic
  assignment of imported definitions.
- Measure the compile-time and runtime effects of grouping small modules and
  splitting large ones.
- Run baseline and generics compilation benchmarks at both optimization levels,
  the runtime suite, and representative real projects such as the benchmark
  runner and headless `sun_ui` libraries.
- Use repeated interleaved runs without overlapping compiler builds or tests.
  Report medians and sample ranges. Do not count a speedup obtained by omitting
  work, weakening correctness, or silently changing the requested profile.
- Require repeatable wall-time improvements beyond run-to-run variation and
  acceptable measured memory, code-size, and runtime tradeoffs before proposing
  a default change. Record those tradeoffs and the chosen limits explicitly.

Immediate deliverable: a feasibility and ownership audit, a recommended partition
design, ordered prototype implementation steps, focused acceptance tests, and a
measurement matrix. Identify unresolved feasibility blockers explicitly.

Eventual deliverable: a native-executable prototype enabled by default on this
experimental branch and a measured
recommendation on partitioning, worker limits, and whether the approach should
become the default. A production default remains contingent on those measurements.

### Branch implementation and ownership audit

The branch defaults to `--jobs auto`. Automatic partitioning uses a soft target
of 10,000 LLVM instructions per unit, independently of CPU count and memory.
Oversized functions stay intact in dedicated units. Remaining functions use
stable source and function ordering, with direct-call affinity. CPU affinity,
cgroup quotas, and memory estimates affect only worker concurrency. Small
programs may expose fewer units than available CPUs. The partition policy is
versioned in artifact cache keys; scheduling settings do not affect those keys.

Use `-j N`, `--jobs N`, or `--num-workers N` for an explicit worker limit, or
`--jobs auto` to restore automatic memory limiting. Explicit limits accept positive
integers up to 256, respect CPU and unit counts, and bypass the memory heuristic.
The CLI setting takes precedence over `SUN_CODEGEN_WORKERS`; that environment
variable remains supported for scripts and can also contain `auto`.
Use `--partition-size N` to change the soft LLVM instruction budget per unit.
The default is 10,000 instructions; oversized functions remain intact. The CLI
setting overrides `SUN_CODEGEN_PARTITION_SIZE`. Partition size affects optimization
boundaries and cache identity; worker count affects only scheduling. Exact unit
counts and the separate original optimization pipeline are no longer selectable.
Worker counts do not change the partition layout. `SUN_BUILD_CONTEXT` no longer
silently forces one worker; custom build subprocesses inherit the chosen policy.
These are experimental limits, not a measured production recommendation.

The implementation is in `src/driver/parallel_compilation/native_compilation.cpp`. Parsing, semantic
analysis, borrow checking, imported definition resolution, debug finalization,
entry-point wrapping, and unreachable-code removal remain on the main thread.
Executable optimization is deferred until after partitioning. Object, LLVM IR,
Moon, and JIT output keep their existing pipelines. Native archives remain native
linker inputs. The versioned partition policy and instruction budget
are included in executable and test build hashes;
worker count is excluded because it changes scheduling only.

| Definition or operation | Ownership in this prototype |
| --- | --- |
| Functions and generic specializations | Exactly one unit; source-file groups where debug metadata survives, otherwise stable symbol groups |
| Imported Moon functions | Same assignment as application functions after import linking and pruning |
| Globals, constants, vtables and exception identity data | Unit zero; other units receive declarations, preserving address identity |
| Static initialization and destruction tables | Unit zero, with the original table order and priorities; referenced functions may live elsewhere |
| Native exception TLS storage and trace depth | Defined before splitting, owned by unit zero; workers do not synthesize storage |
| Exception source tables and unwind information | Prepared and indexed independently for every emitted object |
| Local functions and globals referenced across units | Only cross-unit references are renamed with a module-content digest and made hidden external symbols before cloning |
| Public symbols and foreign declarations | Names and visibility preserved by partitioning; existing executable pruning still applies |
| Aliases, ifuncs, COMDAT and address-taken blocks | Rejected for multiple units pending explicit co-location rules; one unit remains supported |
| Module assembly | Rejected for multiple units because symbol references cannot be safely discovered |

Moon declaration metadata contains module names, but executable LLVM symbols use
portable hashed identities. Source ownership is not guaranteed to be recoverable
from those names. LLVM `DISubprogram` source files survive bitcode serialization
when debug or exception line information is present; stripped libraries and
compiler-generated helpers need the stable symbol fallback. No Moon schema or
format changes are made. Reliable ownership independent of debug configuration
would require optional function ownership metadata preserved by import linking,
with the same fallback for older bundles. Source-file grouping is therefore an
approximation to Sun module grouping, and this remains an evaluation limitation.

The planner visits source groups and function names in sorted order. It estimates
work from instruction counts, combines small groups in the least-loaded unit,
and splits oversized groups at function boundaries. Direct calls to already
assigned functions influence placement when a unit has capacity. It does not
split individual functions or compute strongly connected components. Grouping
is independent of worker count. Optimized builds use LLVM's ThinLTO summary
analysis and function importer before worker optimization. LLVM selects useful bodies across all units, including
helpers with global references or further calls. Imported bodies are available
only for optimization; their original unit remains the emitted owner. ThinLTO
promotes additional locals needed by imported bodies. Anonymous globals receive
stable names before summary generation. This replaces the earlier accessor-only
copying rule. It recovers cross-unit inlining and propagation through imported
bodies without running a combined whole-program optimizer. Keeping all
globals in one unit is deliberately conservative and can make that unit larger.

Each unit is cloned and serialized sequentially. A combined ThinLTO index selects
imports. Workers load bitcode and import the selected bodies into their own
contexts concurrently before optimization. The shared index is read-only while
workers run. Timing reports separate function importing from optimization.
This embeds LLVM's summary/import machinery in Sun's backend; it does not hand
bitcode to the native linker or optimize native archives. Full LTO, ThinLTO
backend caching, and global constant propagation through the combined index are
not enabled. O0 skips summary analysis and importing. Each unit owns fresh pass
managers and a context, even when a worker processes several units. Reusing the O3 pipeline across modules was found to retain stale
inliner state. Workers own their target machines, diagnostic results, and object
paths. All workers are joined before linking and before timing
session destruction. Errors are reported in unit order and temporary objects are
removed on failure. On Darwin, debug objects remain available after linking.
Timing reports include partition/serialization, deserialization, optimization,
and object emission, plus effective unit and worker counts, per-unit worker
identities, and serialized bytes.

With source tracing enabled, the partitioned backend disables tail calls to
preserve callers across unit boundaries. The synthetic native entry adapter
stays unoptimized so source functions cannot disappear into its unindexed body.
Source-level functions still receive the requested O3 pipeline. Native ELF and
Mach-O source indexes are packed to their actual payload size before linking;
unused reservation capacity is removed. Identical inline frame chains are shared
within an index, and adjacent identical source rows are merged. Optimization-only
imports do not receive emitted-function index entries. These constraints
preserve the existing trace tests and must be included in runtime measurements.

Auto reserves the larger of 512 MiB or 64 times the combined serialized input
size for each worker, leaving half the observed available memory as headroom.
Linux discovery uses MemAvailable and visible cgroup v2 memory limits. Unknown
available memory permits one automatic worker; an explicit worker limit can
still use the detected cores. This is a conservative startup estimate, not a
hard memory limit or continuous feedback controller. It cannot guarantee that
other processes or unusually large optimizations will not exhaust memory.
Original IR and all serialized units remain resident; measure their cost before
considering a streaming queue.

### Remaining acceptance work

1. Add ownership metadata independent of debug configuration if measurements
   justify replacing the source-file and symbol fallback. Add explicit
   co-location rules before accepting aliases, COMDAT, ifuncs, or block addresses.
2. Compare grouping strategies on applications with many small modules and very
   large individual modules. Decide whether stronger call-graph grouping or
   streaming serialization is justified by observed bottlenecks.
3. Run sustained runtime benchmarks and measure individual object sizes before
   recommending a production default. Process-startup smoke timings are not
   sufficient evidence about runtime performance.
4. Extend platform-specific worker limits beyond Linux cgroup v2 and design a
   shared concurrency budget for outer package schedulers.

The executable ownership tests, serial and parallel optimized execution tests,
byte-identical worker-count comparison, and full regression suite exercise the
implemented prototype. See the validation results below for the remaining test
failure and platform skips.

The deterministic size policy was checked with the full regression suite:
3,854 tests passed, eight were skipped, two were disabled, and the existing
`Modules.config_moon_url_is_fetched_and_imported` package-identity test failed.
Automatic partitions are byte-identical across CPU affinities, and automatic
executables are byte-identical with one and two workers at O0 and default
optimization. Tests also cover size boundaries, dedicated oversized functions,
and cache reuse when CPU affinity or worker settings change.

A single-sample comparison on eight available CPUs produced 29 automatic units
for baseline and 12 for generics. This is a smoke measurement, not a statistically
established performance result. All runtime output checksums matched across
single-module, eight-unit, and automatic builds at both optimization settings.
The runtime checks include process startup and do not establish sustained runtime
performance equivalence.

| Optimized workload | Eight units / automatic build seconds | Eight units / automatic peak MiB | Eight units / automatic executable MB |
| --- | --- | --- | --- |
| Baseline | 4.91 / 5.29 | 913 / 773 | 5.22 / 5.15 |
| Generics | 1.75 / 1.75 | 403 / 376 | 1.27 / 1.25 |

The automatic baseline layout incurs some extra compilation overhead versus the
fixed eight-unit layout while reducing measured peak memory. Partition policy
changes can alter optimization results; worker-count changes cannot alter the
partition layout. The initial instruction budget remains a tuning choice.

| Experiment | Partition size (instructions) | Workers | Profiles |
| --- | --- | --- | --- |
| Default policy | 10000 | CPU/memory limit | O0, default |
| Scheduling only | 10000 | 1, 2, 4, 8 | O0, default |
| Optimization scope | 5000, 20000, 4294967295 | 1 | O0, default |

Use repeated interleaved clean builds, preserve the generated inputs, and report
medians and sample ranges. Do not compare benchmark times while compiler builds
or tests are running. Full benchmark and runtime evidence is required for a
production recommendation; enabling this experimental branch does not establish
a speedup.

### Earlier prototype findings

The initial eight-unit prototype reduced optimized compilation time, but grew
the generics executable from 6.59 MB to 23.05 MB. Most growth was unused exception
source-index reservation capacity; lost cross-unit inlining also increased code
size. Those measurements are retained in `build/parallel-codegen-final` for
comparison, but do not describe the current implementation.

The current implementation packs native source indexes, shares identical frame
chains within each index, and uses ThinLTO importing to recover cross-unit
optimization. Symbol promotion is restricted to cross-unit references and
ThinLTO exports. The measured comparison below includes those fixes.

### Historical eight-unit and ThinLTO validation

These results predate deterministic size-based partitioning. The earlier
CPU-based policy changed unit counts with affinity; that behavior has been
replaced. Current validation and measurements appear above.

The benchmarked compiler also rebuilt the UI and plotting libraries. Their
31 UI tests and 10 plotting tests pass with one and eight units at O0 and the
default profile. The benchmark runner builds and its help invocation succeeds
in all four configurations. These use isolated source copies under
`tmp/parallel-real`, with manifests pinned to freshly built local libraries and
unrelated graphical/network dependency setup omitted. Logs and results are in
`build/parallel-real`.

The comparison below predates the worker CLI and removal of the small-program
threshold; its large workloads selected the same eight-unit layout. It uses
three interleaved clean builds per configuration,
LLVM 20 on a Ryzen 9 7950X, and affinity to eight CPUs. It compares the
original pipeline, automatic planning, and explicit eight units/eight workers at
O0 and the default profile. Automatic planning selects eight units/eight workers
for both inputs. All runtime checksum checks agree. Commands, compiler digest,
stage records, resource use, and section sizes are in
`build/parallel-thinlto-comparison`. The earlier expanded scheduling run in
`build/parallel-thinlto-workers-final` was interrupted and is not the source of
these repeated results.
The preserved November synthetic inputs use the same installed stdlib in all
configurations, including its compiler-fingerprint warning. The real-project
checks use freshly built libraries instead.

Times are medians in seconds; ranges cover the three samples. Sizes are decimal
MB. RSS is the largest observed KiB converted to MiB.

| Workload/profile | Original time | Automatic time | Peak RSS MiB, original → automatic | Executable MB, original → automatic |
| --- | ---: | ---: | ---: | ---: |
| baseline, O0 | 3.589 (3.563–3.649) | 3.098 (3.029–3.144) | 607 → 797 | 9.40 → 9.45 |
| baseline, default | 12.393 (12.235–12.571) | 4.950 (4.943–4.960) | 842 → 915 | 5.96 → 5.22 |
| generics, O0 | 1.582 (1.572–1.680) | 1.412 (1.360–1.423) | 308 → 377 | 2.53 → 2.54 |
| generics, default | 3.201 (3.179–3.212) | 1.773 (1.772–1.823) | 361 → 405 | 1.35 → 1.27 |

The automatic optimized builds are about 2.5 times and 1.8 times faster than the
original pipeline. Explicit eight-unit/eight-worker medians are 4.841 seconds
for baseline and 1.721 seconds for generics; automatic resource/work estimation
adds some overhead. Optimized CPU time increases from 12.36 to 13.79 seconds for
baseline and 3.18 to 3.81 seconds for generics. Parallelism trades additional CPU
work and memory for shorter elapsed time.

In that comparison, the earlier 23.05 MB generics executable became 1.27 MB, smaller than the equally
compacted original pipeline's 1.35 MB. Generics machine code decreases from
314,491 to 292,875 bytes; its source indexes decrease from 761,608 to 676,280
bytes. Baseline machine code still grows about 4.5%, although its smaller source
indexes reduce total executable size. These checks do not establish sustained
runtime performance; the synthetic executions are shorter than a millisecond.

The experimental branch uses the partitioned pipeline for all native executables,
including those small enough to fit in one unit. Sustained runtime tests,
individual object-size measurements, and broader platform resource discovery
remain necessary before recommending a production default.

#### Example timings from full sun build of sun_ws

```
[sun][info]: Stage timings (inclusive / exclusive, seconds)
  custom build script                    : 88.316633 / 88.316633 s
  LLVM optimization                      : 38.886389 / 38.886389 s
  Moon library compilation               : 32.285951 / 0.996893 s
  input hashing                          : 19.998306 / 11.538285 s
  input compilation                      : 16.890171 / 0.443701 s
  machine code generation                : 14.338214 / 14.338214 s
  dependency resolution                  : 8.459756 / 0.171647 s
  Moon library serialization             : 3.312015 / 3.312015 s
  Moon library linking                   : 2.845662 / 2.845662 s
  semantic analysis                      : 2.026048 / 2.026048 s
  package build tool execution           : 1.890247 / 1.890247 s
  Moon library import loading            : 1.664623 / 1.664623 s
  LLVM IR generation                     : 1.216602 / 1.216602 s
  exception source indexing              : 1.004122 / 1.004122 s
  native linker execution                : 0.917433 / 0.917433 s
  artifact cache lookup                  : 0.829481 / 0.829481 s
  artifact finalization                  : 0.808636 / 0.808636 s
  Moon library cleanup                   : 0.729074 / 0.729074 s
  LLVM module verification               : 0.675824 / 0.675824 s
  compiler cleanup                       : 0.457978 / 0.457978 s
  object file rewriting                  : 0.289438 / 0.289438 s
  borrow checking                        : 0.180327 / 0.180327 s
  source parsing                         : 0.130921 / 0.130921 s
  unreachable definition removal         : 0.091644 / 0.091644 s
  exception source preparation           : 0.057464 / 0.057464 s
  system dependency check or installation: 0.046822 / 0.046822 s
  syntax lowering                        : 0.029215 / 0.029215 s
  native linker setup                    : 0.026309 / 0.018037 s
  native symbol preparation              : 0.017832 / 0.017832 s
  object resource cleanup                : 0.010528 / 0.010528 s
  external tool lookup                   : 0.007560 / 0.007560 s
  temporary object file cleanup          : 0.007551 / 0.007551 s
  compiler driver setup                  : 0.003629 / 0.003629 s
  object file output setup               : 0.003355 / 0.003355 s
  custom build library flag query        : 0.002673 / 0.002673 s
  package setup                          : 0.002073 / 0.002073 s
  C binding generation                   : 0.001791 / 0.001791 s
  compilation job setup                  : 0.001587 / 0.001587 s
  exception runtime preparation          : 0.000712 / 0.000712 s
  target machine setup                   : 0.000357 / 0.000357 s
  temporary runtime file cleanup         : 0.000258 / 0.000258 s
  object file reading                    : 0.000224 / 0.000224 s
  object file flush                      : 0.000058 / 0.000058 s
  exception runtime storage setup        : 0.000035 / 0.000035 s
  command setup                          : 0.000027 / 0.000027 s
  native linker diagnostics              : 0.000003 / 0.000003 s
  total                                  : 176.752362 s
  unaccounted                            : 2.775817 s
```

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
