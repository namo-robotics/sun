# Compilation profile after stage decoupling

Investigation date: December 18, 2026. This is a new baseline for the
[remaining performance plan](compilation-performance-plan.md), not a claim that
partitioning or the overall plan is complete.

The initial measurements below predate the borrow-checker fix. For the measured
improvement and current index design, see [Storage-index follow-up](#storage-index-follow-up)
and [Published declaration ownership index](#published-declaration-ownership-index).
The benchmark PDF examples used a different, older installed compiler and are
not measurements of this compiler revision.

## Method

The measured compiler is Sun dev `9c2baf7aaed4`, built in Release mode with
Clang/LLVM 20.1.8. The comparison uses Clang++ 20.1.8 and Rust 1.100.1, on the same
Ryzen 9 7950X host, restricted to logical CPUs 0–7. The existing development
compiler was configured as Debug, so a separate Release build was necessary.
The standard library was rebuilt with that compiler before measurements.

The preserved November inputs contain 256 modules and 8,192 concrete transforms
for baseline, and 2,048 concrete specializations for generics. Their source
hashes, compiler hashes, commands, outputs, stage records, and resource samples
are retained under workspace `build/sun-performance-current/`. Investigation
scripts are under workspace `tmp/sun-performance/`. These are local evidence,
not repository dependencies.

Two experiments are kept separate:

- **Scheduling:** three interleaved clean builds per workload/profile with one
  and eight workers. All use a 10,000-instruction partition budget and the same
  eight-CPU affinity. Worker order alternates between rounds.
- **Language comparison:** one preparation build and three measured clean builds
  per workload/profile/language, rotating language order between rounds. C++
  uses separate translation units and Ninja with eight jobs. Rust uses its
  default code-generation-unit policy, with incremental compilation and optional
  LTO off. Sun uses eight workers and the same partition budget.

Sun's profiles are `-O0` and its normal optimized pipeline. C++ uses C++17,
`-O0`/`-O3`, `-fno-lto`, and `-ffp-contract=off`. Rust uses edition 2024,
`-C opt-level=0`/`3`, and `-C lto=off`. No run requests debug information or
native CPU tuning. Compiler builds and tests do not overlap measurements.
System caches remain warm; installed standard libraries are not rebuilt inside
the timed application builds.

Every application build is forced or uses a fresh object directory. Every
executable is checked with runtime seeds 1 and 42. The baseline outputs are
654691 and 814795; generics outputs are 925547 and 498666. All languages agree.
This preserves each language's ordinary compilation model and runtime safety
semantics; it does not force identical generated instructions or linker inputs.

## Pre-fix language comparison

Times are median seconds, with the full range of three measured samples.

| Workload/profile | Sun | C++ | Rust |
| --- | ---: | ---: | ---: |
| Baseline, O0 | 9.54 (9.27–10.04) | 1.10 (1.09–1.14) | 1.56 (1.55–1.56) |
| Baseline, optimized | 11.69 (11.51–11.75) | 2.26 (2.20–2.41) | 1.65 (1.65–1.68) |
| Generics, O0 | 2.44 (2.37–2.47) | 0.25 (0.24–0.26) | 0.20 (0.20–0.20) |
| Generics, optimized | 2.82 (2.82–2.88) | 0.38 (0.37–0.38) | 0.27 (0.26–0.27) |

Sun's optimized baseline is about 5.2 times slower than C++ and 7.1 times slower
than Rust here. Its optimized generics workload is about 7.4 and 10.4 times
slower, respectively. These are results for these two applications, not a
universal ranking of language implementations.

## What native parallelism buys

The fixed policy produces 27 baseline units and 10 generics units. All six Sun
executables per workload/profile in the scheduling experiment are byte-identical
across worker counts and repetitions.

| Workload/profile | One worker | Eight workers |
| --- | ---: | ---: |
| Baseline, O0 | 10.85 (10.83–11.08) | 9.60 (9.54–9.72) |
| Baseline, optimized | 18.28 (18.24–18.34) | 11.70 (11.67–11.91) |
| Generics, O0 | 2.84 (2.83–2.84) | 2.46 (2.42–2.48) |
| Generics, optimized | 4.52 (4.46–4.54) | 2.82 (2.81–2.92) |

Eight workers improve optimized wall time by about 1.56 times for baseline and
1.60 times for generics. This compares scheduling of the same partitions; one
worker is not the former combined-module optimization pipeline.

For optimized baseline, median user-plus-system CPU time rises from about
18.23 to 19.99 seconds, and maximum observed RSS rises from 690 to 809 MiB.
For optimized generics, CPU time rises from 4.48 to 4.70 seconds and maximum RSS
from 339 to 409 MiB. Executable sizes stay about 4.82 MB and 1.27 MB,
respectively. GNU time's RSS describes the largest observed process RSS; it is
not a sum of simultaneous child-process memory.

## Pre-fix elapsed-time breakdown

These are median stage durations from the eight-worker scheduling runs at the
optimized profile. The worker interval runs from the first unit's start to the
last unit's finish. Unlike summing per-worker optimization durations, it counts
overlapping work once.

| Stage or interval | Baseline seconds | Generics seconds |
| --- | ---: | ---: |
| Semantic analysis | 1.555 | 0.757 |
| Borrow checking | 4.166 | 0.553 |
| Initial LLVM IR generation | 0.955 | 0.167 |
| Partitioning, serialization, and import planning | 2.463 | 0.411 |
| Native worker interval | 1.368 | 0.377 |
| Input hashing | 0.287 | 0.284 |
| Native linker execution | 0.018 | 0.012 |
| Unaccounted elapsed time | 0.017 | 0.005 |

The first four serial stages alone consume about 9.14 seconds of the baseline's
11.70 seconds. Even eliminating the entire measured worker interval would leave
more than ten seconds. Additional worker scheduling improvements cannot close
the observed gap by themselves.

Worker-stage sums answer a different question: baseline workers accumulate
about 3.04 seconds importing functions, 2.99 seconds optimizing, and 2.93 seconds
generating machine code. Those are sums of overlapping elapsed durations, not
additional wall time and not direct CPU-time measurements. LLVM remains relevant,
but the present critical path starts earlier.

## Instrumentation and profiling limits

Four additional scopes in the existing timing registry separate:

- Per-checker field storage and initial loan/storage setup.
- Cloning one compilation unit from the combined LLVM module.
- Bitcode serialization for unit isolation and the cross-unit symbol digest.
- ThinLTO summary construction, summarized bitcode preparation, and import planning.

These scopes use the existing opt-in `--time` / `SUN_TIMINGS_DIR` mechanism.
They preserve parent/child accounting, including when a diagnostic unwinds a
scope. Setup is nested inside borrow checking; cloning, serialization, and
import planning are nested inside partition preparation. Add exclusive durations
when breaking down a parent; do not add a child's duration to its parent's
inclusive duration.

Kernel settings (`perf_event_paranoid=4`) prevented `perf` sampling even outside
the sandbox. The installed `gprofng` signal profiler ran, but warned about signal
blocking and its collection timer changing. Its attributed CPU time was also
substantially below independently reported CPU time. Those trial profiles are
retained under `profiles/`, but their percentages are not used in the findings.
No system profiling settings were changed.

This investigation supplies measured stage and focused-scope profiles. It does
not yet supply exact per-pass LLVM invocation profiles. The plan's in-process
LLVM pass instrumentation remains unfinished. Native worker timing alone cannot
identify a particular optimization pass as the cause of an observed cost.

## Focused findings

The instrumented optimized baseline was run three times. Its median borrow
checking duration is 4.255 seconds: **4.104 seconds in storage setup** and
0.150 seconds in the remaining validation/body checking. There are 8,450 setup
invocations. The O0 diagnostic has the same invocation count and spends 4.039
of 4.187 borrow-checking seconds in setup.

The constructor in
[`semantic_unit_checker.cpp`](src/borrow_checker/semantic_unit_checker.cpp)
scans every declaration three times for each checked function or initializer:
once to find the maximum local ID for synthesized field-storage keys, once to
select storage belonging to the function, globals, or captures, and once to
initialize globals. This introduces work proportional to the number of checkers
multiplied by the number of declarations, even when a function has few locals.
The timer measures the whole constructor, including field-storage construction;
it does not separately attribute each scan's cost.

The optimized generics diagnostic spends 0.521 of 0.562 borrow-checking seconds
in setup, across 2,113 invocations. These generics and O0 focused measurements
are single diagnostic builds, not new repeated benchmark medians.

A fresh optimized **standard-library Moon build** takes 5.51 seconds externally.
Its stage report attributes 2.453 seconds to LLVM optimization, 1.177 seconds to
storage setup across 2,739 invocations, 0.098 seconds to the rest of borrow
checking, 0.865 seconds to semantic analysis, and 0.257 seconds to initial IR
generation. This is one real-library diagnostic, not a statistically established
library-build comparison. Moon compilation uses the existing combined-module
pipeline; it does not exercise native executable partitioning.

The optimized baseline's median partition-preparation breakdown is:

| Work within partition preparation | Seconds |
| --- | ---: |
| ThinLTO import planning | 1.182 |
| Unit cloning | 0.401 |
| Initial unit/digest bitcode serialization | 0.407 |
| Remaining planning, verification, cleanup, and other work | 0.426 |
| Total partition preparation | 2.417 |

There are 27 clone calls and 28 initial serialization calls: one for each unit
and one for the combined-module symbol digest. The ThinLTO planning scope
includes another sequence of reading those units, constructing summaries,
writing summarized bitcode, reading summary indexes, and selecting imports.
Its duration is separate from the workers' later function importing.

For instrumentation overhead, three interleaved optimized baseline builds with
JSON timing disabled took a median 11.88 seconds (11.81–11.90); enabled builds
took 11.97 seconds (11.83–11.98). The median difference is 0.09 seconds, about
0.8%, with overlapping ranges. This compares all timing enabled versus disabled
in the instrumented binary, not just the four added scopes. All six executables
are byte-identical. Treat small timing differences as noise until repeated.

## Storage-index follow-up

The earlier tables above describe the pre-fix compiler. The initial optimization
constructed a declaration index once per `BorrowChecker::check` invocation. It
recorded the maximum declaration local ID, storage grouped by owner, and globals.
Each function, initializer, or assertion selected only its owned storage, captures,
and globals. Selected positions were sorted and deduplicated in original table
order, preserving field-key assignment even when local IDs are sparse. Loan,
move, and initialization state remained private to each checker. The measured
storage-setup timer included both index construction and per-checker setup.

A controlled comparison retained the pre-change Release compiler and rebuilt the
same Release configuration with the fix. Both compilers used the same standard
library artifact, preserved inputs, CPUs 0–7, eight workers, 10,000-instruction
partition budget, and forced optimized builds. One warmup per compiler/workload
preceded three measured builds, alternating compiler order between rounds. No
compiler builds or tests overlapped measurements. Every executable passed the
seed-1 and seed-42 checksum checks.

| Optimized workload | Metric | Before (seconds) | After (seconds) |
| --- | --- | ---: | ---: |
| Baseline | Storage setup, including shared index | 4.096 | 0.014 |
| Baseline | Entire borrow-checking stage | 4.247 | 0.141 |
| Baseline | End-to-end compilation | 11.831 | 7.675 |
| Generics | Storage setup, including shared index | 0.538 | 0.005 |
| Generics | Entire borrow-checking stage | 0.579 | 0.040 |
| Generics | End-to-end compilation | 2.898 | 2.398 |

These are medians, not sums of independently measured stages. Baseline total-time
ranges were 11.755–11.847 seconds before and 7.607–7.704 after; generics ranges were
2.876–2.931 and 2.379–2.408 seconds. Baseline compilation took about 35% less time;
generics took about 17% less. This comparison measures the storage-index change,
not the older installed compiler used in the benchmark PDF examples.

The compared before/after executables have identical `.text`, `.rodata`, and
`.data` sections for both workloads. Whole executable hashes differ; no claim of
byte-identical executable artifacts is made. The full CTest suite completed with
zero failures (six platform-dependent skips and two disabled lexer benchmarks),
including a new regression exercising global fields and captured fields owned by
a different callable.

Commands, compiler/library/source hashes, raw timing reports, resource samples,
checksums, and summaries are retained in workspace
`build/sun-borrow-index/comparison/`; the comparison script is in
`tmp/sun-borrow-index/compare.py`. The index still selects globals for every
checker; this change does not establish scaling for programs with many globals.

## Published declaration ownership index

The reusable ownership index now belongs to the published `DeclarationTable`.
`SemanticUnitBuilder::publish()` builds it after validation and ownership
completion, before transferring the immutable unit to consumers. `ownedBy()`
returns direct children in table allocation order, with an absent local ID
selecting root declarations. `allocationPosition()` and `maximumLocalId()` avoid
reconstructing generic ordering and local-ID metadata in consumers. Queries
reject foreign local IDs; empty valid selections return an empty read-only span.
Interrupted snapshots keep their existing separate access model.

The borrow checker retains only borrow-specific global-storage selection,
filtering of owned/captured storage, field keys, and independent mutable checking
state. It no longer constructs a private ownership map. Repeated checks of one
published unit reuse its index. Index construction is now accounted for during
semantic publication rather than in the borrow-checker storage-setup timer, so
end-to-end time must accompany any comparison of stage times.

Regression tests cover root and empty selections, foreign owners and positions,
and table allocation order that differs from local-ID order. The full correctness
suite passed with zero failures (the same six skips and two disabled lexer
benchmarks).

A second controlled comparison used the private-index implementation as the
reference and the published index as the candidate, with the same Release
configuration, library artifact, workload sources, CPU set, warmup, sample count,
and alternating order. Baseline total medians were 7.937 versus 7.641 seconds,
with overlapping ranges of 7.505–7.957 and 7.497–7.946 seconds. Generics medians
were 2.302 versus 2.300 seconds, with ranges of 2.290–2.309 and 2.298–2.312 seconds.
These results preserve the earlier performance improvement; they do not establish
an additional speedup from relocating the index. Baseline borrow checking stayed
near 0.14 seconds. All checksum checks passed, and the compared `.text`, `.rodata`,
and `.data` sections match for both workloads.

This comparison is retained under workspace `build/sun-declaration-index/`, with
its reproducible script at `tmp/sun-declaration-index/compare.py`.

## Next implementation order

1. **Reduce serial partition preparation.** Investigate the initial bitcode
   write followed by parsing and reserialization for ThinLTO summaries. Separate
   summary construction and import selection further before changing the path.
   Compare any removal of round trips or repeated whole-module processing against
   the fixed partition layout, emitted symbols, debug/source indexes, and memory
   costs. The decoupled semantic unit makes direct per-unit IR generation a
   possible later design; it is not justified merely by having immutable input.
2. **Profile semantic analysis and initial IR generation more narrowly.** Together
   they consume about 2.51 seconds on the optimized baseline. Use scoped timing
   or trustworthy CPU sampling to distinguish publication/validation, lookup,
   specialization, and backend lowering before selecting a change. Input hashing
   also merits investigation on smaller builds, where its roughly 0.28 seconds
   is a substantial fraction of elapsed time.
3. **Complete in-process LLVM pass profiling.** It remains particularly relevant
   for Moon libraries: LLVM optimization is the largest standard-library stage.
   Preserve unit/worker identity and nesting, and audit legacy timer thread
   safety. Do not globally disable passes based on the incomplete signal profiles.

For each optimization, repeat the same clean-build matrix and checksum checks,
measure memory and artifact sizes, and run the relevant semantic, ownership,
exception, and library regressions. Runtime benchmarking remains necessary when
an optimization changes generated code or optimization boundaries. No production
partition-size or worker-limit recommendation follows from this investigation.

## Validation and reproduction

The instrumentation adds timing scopes only. Release compiler and development
test-target builds succeeded. Twenty-two focused timing, partition-ownership,
import, and borrow-checker tests passed, including rejected double mutable borrows
and use after move. All scheduling, language-comparison, and focused diagnostic
executables passed both checksum checks. The full compiler regression suite was
not rerun for these timing-only changes.

From the Sun repository root, a fresh diagnostic uses the preserved workload:

```sh
SUN_PATH="$PWD" \
SUN_TIMINGS_DIR=../../build/sun-performance-current/manual-timings \
taskset -c 0-7 ../../build/sun-performance-release/sun \
  -c ../../tmp/sun_benchmarks/run-1796051935980-65405/generated-sun/main.sun \
  -o ../../build/sun-performance-current/manual-app \
  --lib-path ../../build/sun-performance-release \
  --jobs 8 --partition-size 10000 --force-rebuild
```

Use `generated-generics-sun/main.sun` for generics and add `-O0` for the
unoptimized profile. Select CPUs from the current host's allowed affinity mask
when reproducing elsewhere. Source and compiler identities, raw measurements,
comparison graphs/commands, focused timing records, and summaries are retained
in `build/sun-performance-current` at the workspace root. In particular,
`summary.json` covers scheduling, `comparison/summary.json` covers languages,
`critical-path.json` separates worker wall time, and `diagnostics/stages.json`
contains the focused scopes. Failed sandbox preparation attempts and unreliable
signal-profile trials are excluded from measured samples.
