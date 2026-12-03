# Timing architecture

Each thread has its own active timing context. Threads can share one
`TimingSession`, which owns their records and protects record access with a mutex.
The timing system records work; it does not create worker threads itself.
Worker context propagation is currently exercised by the concurrency test, not
by production compiler workers.

## Example: building an application

Assume `sun build --time-stages` builds an executable named `app` on a cache
miss. The diagram shows selected stages, omitting intermediate work. The worker
branch illustrates how context propagation would work if parsing were delegated
to a joined worker; it is not the current production execution path.

Box colors identify types, not timing categories:
blue = session, teal = context, purple = binding, orange = stage, pink = job,
gray = static definition, green = output, and white = command.

```mermaid
flowchart TB
    command["sun build --time-stages"]:::command
    session["TimingSession"]:::session
    definitions["timing_stages"]:::definition
    command --> session

    subgraph main["Main thread"]
        mainBinding["TimingBinding"]:::binding
        mainContext["TimingContext"]:::context
        setup["CommandSetup"]:::stage
        job["app job"]:::job
        cache["CacheLookup"]:::stage
        compile["CompileInputs"]:::stage
        parse["Parse"]:::stage
        mainBinding --> mainContext
        mainContext --> setup --> job --> cache --> compile --> parse
    end

    subgraph worker["Worker (illustrative)"]
        workerBinding["TimingBinding"]:::binding
        workerContext["TimingContext"]:::context
        workerParse["Parse"]:::stage
        workerBinding --> workerContext --> workerParse
    end

    session --> mainBinding
    compile -.->|"copy context"| workerBinding
    definitions -.-> compile
    definitions -.-> parse
    definitions -.-> workerParse
    parse -->|"record"| session
    workerParse -.->|"record"| session
    session -->|"finish()"| summary
    session -->|"finish()"| json
    summary["stderr summary"]:::output
    json[".sun/timings/*.json"]:::output

    classDef command fill:#ffffff,stroke:#475569,color:#0f172a
    classDef session fill:#dbeafe,stroke:#2563eb,color:#172554
    classDef context fill:#ccfbf1,stroke:#0f766e,color:#134e4a
    classDef binding fill:#ede9fe,stroke:#7c3aed,color:#3b0764
    classDef stage fill:#ffedd5,stroke:#c2410c,color:#7c2d12
    classDef job fill:#fce7f3,stroke:#be185d,color:#831843
    classDef definition fill:#e2e8f0,stroke:#64748b,color:#0f172a
    classDef output fill:#dcfce7,stroke:#15803d,color:#14532d
```

Both parsing alternatives write to the same session shown above. A worker would
first be joined, then `CompileInputs` would finish. The job would be marked
successful after the build completes, and the session would write the reports.
The worker and main thread can share a parent record without sharing their
mutable contexts or their thread IDs. Their job is derived from that parent chain.

## Responsibilities

| Type | Responsibility |
| --- | --- |
| [`TimingRecord`](timing_record.h) | Stores one invocation, its parent record ID, timestamps, and optional job metadata. |
| `TimingContext` | Borrows a session pointer and carries the current stage invocation ID. It owns no records and starts no timers. |
| `TimingBinding` | Installs a context on the current thread, saving the previous context and restoring it on destruction. |
| `TimingStage` | Starts a record and makes it the parent of nested stages. `finish()` closes the record and restores the previous context; destruction also calls `finish()`. |
| `ScopedTimingJob` | Adds product, output, cache, and outcome metadata to a stage representing a compilation job. |
| `TimingSession` | Collects invocation records and produces reports. Its binding activates the session on the constructing thread. |
| [`timing_stages`](stage_definitions.h) | Owns the immutable definitions, categories, and report labels in `stage_definitions.cpp`. |

## Stage invocation identifiers

A `TimingContext` has no ID of its own. These IDs always refer to invocation
stage invocations in the same `TimingSession`, not contexts or static stage
definitions. Each invocation has exactly one `TimingRecord`. Two parsing calls
share the `Parse` definition but have different `stageId` values.
Zero means no record.

| Field | Meaning |
| --- | --- |
| `TimingRecord::stageId` | This particular stage or job invocation. |
| `TimingRecord::parentStageId` | The immediate enclosing stage or job record. |
| `TimingContext::currentStageId` | The active stage invocation; the next stage becomes its child. |
| `TimingStage::stageId_` | The stage's active invocation record; cleared by `finish()`. |

For example, if job **1** contains compilation stage **2**, which contains parsing
stage **3**, parsing has `stageId = 3` and `parentStageId = 2`. Following the
parent chain reaches record **1**, whose stage category is `Job`. There is no
separate job identifier stored in the record or context.

While parsing is active, the context has `currentStageId = 3`, so a new nested
stage becomes its child. Reporting derives the nearest job ancestor from these
parent links. A job record belongs to itself; records without a job ancestor
have no job membership.

JSON retains `id` and `parent_id`, which map to `stageId` and `parentStageId`.
Its `job_id` field is derived during reporting for compatibility; it is zero
when there is no enclosing job.

## Walkthrough: two nested stages

This example uses one thread, one session, and no compilation job. It collects
records without printing or writing reports, so we can focus on the objects.

```text
 1 | using sun::support::TimingSession;
 2 | using sun::support::TimingStage;
 3 | /** Short name for the registered timing operations. */
 4 | namespace TimingStages = sun::support::timing_stages;
 5 |
 6 | {
 7 |   TimingSession session(true, false);
 8 |   TimingStage compileStage(TimingStages::CompileInputs);
 9 |   TimingStage parseStage(TimingStages::Parse);
10 |
11 |   parseStage.finish();
12 |   compileStage.finish();
13 |   session.finish(0);
14 | }
```

The tables show logical memory contents, not byte layouts. `S` means `&session`.
Contexts show their `currentSession` and `currentStageId` fields explicitly. Assume this thread has timing
ID `1` and no previously active session. `t1` through `t5` are successive readings
of the session clock; a record's `end = -1` means it is still running. Fields
unrelated to this example are omitted.

The current context lives in thread-local storage. The saved contexts belong to
the binding and stage objects. The records belong to the session, not the stages.
Static stage definitions exist throughout and never change.

### 0. Before line 7: session not yet constructed

Only the empty thread-local context exists; none of the local objects have been constructed.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: nullptr, currentStageId: 0}` |

### 1. Line 7: construct `session`

Its binding saves the empty context and installs `{currentSession: S, currentStageId: 0}`. The session clock starts.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: S, currentStageId: 0}` |
| `session.binding_.prevContext_` | `{currentSession: nullptr, currentStageId: 0}` |
| `session` | `finished_ = false`, `elapsed_ = 0`, `exitCode_ = 1` |
| `session.records_` | Empty |

### 2. Line 8: construct `compileStage`

The stage saves the current context. The session creates record 1, and the stage makes it the current parent.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: S, currentStageId: 1}` |
| `session.binding_.prevContext_` | `{currentSession: nullptr, currentStageId: 0}` |
| `session` | `finished_ = false`, `elapsed_ = 0`, `exitCode_ = 1` |
| `compileStage` | `stageId_ = 1`, `prevContext_ = {currentSession: S, currentStageId: 0}` |
| `session.records_[0]` | `stageId = 1`, `stage = &TimingStages::CompileInputs`, `parentStageId = 0`, `thread = 1`, `start = t1`, `end = -1` |

### 3. Line 9: construct `parseStage`

Parsing saves the context whose parent is record 1. Its new record therefore belongs to compilation. The `compileStage` object stays unchanged.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: S, currentStageId: 2}` |
| `session.binding_.prevContext_` | `{currentSession: nullptr, currentStageId: 0}` |
| `session` | `finished_ = false`, `elapsed_ = 0`, `exitCode_ = 1` |
| `compileStage` | `stageId_ = 1`, `prevContext_ = {currentSession: S, currentStageId: 0}` |
| `parseStage` | `stageId_ = 2`, `prevContext_ = {currentSession: S, currentStageId: 1}` |
| `session.records_[0]` | `stageId = 1`, `stage = &TimingStages::CompileInputs`, `parentStageId = 0`, `thread = 1`, `start = t1`, `end = -1` |
| `session.records_[1]` | `stageId = 2`, `stage = &TimingStages::Parse`, `parentStageId = 1`, `thread = 1`, `start = t2`, `end = -1` |

### 4. Line 11: call `parseStage.finish()`

Record 2 receives its end time. The stage restores its saved context and clears its ID. Its saved context and the session record remain in memory.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: S, currentStageId: 1}` |
| `session.binding_.prevContext_` | `{currentSession: nullptr, currentStageId: 0}` |
| `session` | `finished_ = false`, `elapsed_ = 0`, `exitCode_ = 1` |
| `compileStage` | `stageId_ = 1`, `prevContext_ = {currentSession: S, currentStageId: 0}` |
| `parseStage` | `stageId_ = 0`, `prevContext_ = {currentSession: S, currentStageId: 1}` |
| `session.records_[0]` | `stageId = 1`, `stage = &TimingStages::CompileInputs`, `parentStageId = 0`, `thread = 1`, `start = t1`, `end = -1` |
| `session.records_[1]` | `stageId = 2`, `stage = &TimingStages::Parse`, `parentStageId = 1`, `thread = 1`, `start = t2`, `end = t3` |

### 5. Line 12: call `compileStage.finish()`

Record 1 receives its end time. The current context returns to the session with no enclosing stage.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: S, currentStageId: 0}` |
| `session.binding_.prevContext_` | `{currentSession: nullptr, currentStageId: 0}` |
| `session` | `finished_ = false`, `elapsed_ = 0`, `exitCode_ = 1` |
| `compileStage` | `stageId_ = 0`, `prevContext_ = {currentSession: S, currentStageId: 0}` |
| `parseStage` | `stageId_ = 0`, `prevContext_ = {currentSession: S, currentStageId: 1}` |
| `session.records_[0]` | `stageId = 1`, `stage = &TimingStages::CompileInputs`, `parentStageId = 0`, `thread = 1`, `start = t1`, `end = t4` |
| `session.records_[1]` | `stageId = 2`, `stage = &TimingStages::Parse`, `parentStageId = 1`, `thread = 1`, `start = t2`, `end = t3` |

### 6. Line 13: call `session.finish(0)`

The session stores its total elapsed duration and successful exit code. This does not restore the binding or delete records. Reporting can still read both completed records.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: S, currentStageId: 0}` |
| `session.binding_.prevContext_` | `{currentSession: nullptr, currentStageId: 0}` |
| `session` | `finished_ = true`, `elapsed_ = t5`, `exitCode_ = 0` |
| `compileStage` | `stageId_ = 0`, `prevContext_ = {currentSession: S, currentStageId: 0}` |
| `parseStage` | `stageId_ = 0`, `prevContext_ = {currentSession: S, currentStageId: 1}` |
| `session.records_[0]` | `stageId = 1`, `stage = &TimingStages::CompileInputs`, `parentStageId = 0`, `thread = 1`, `start = t1`, `end = t4` |
| `session.records_[1]` | `stageId = 2`, `stage = &TimingStages::Parse`, `parentStageId = 1`, `thread = 1`, `start = t2`, `end = t3` |

### 7. Line 14: leave the scope

Destruction runs in reverse order: `parseStage`, `compileStage`, then `session`. The stages are already finished, so their destructors do nothing further. The session is also already finished. Its records are destroyed, and its binding restores the original context.

| Memory location | Contents |
| --- | --- |
| `TimingBinding::currentContext_` | `{currentSession: nullptr, currentStageId: 0}` |
| `parseStage`, `compileStage` | Destroyed |
| `session`, including its binding and records | Destroyed |

The changing `currentStageId` was `0 → 1 → 2 → 1 → 0`. The binding handled
activating and restoring the session; each stage handled activating and restoring
its parent relationship. No context was stored in a global stack: each object
kept the particular previous context it needed to restore.

## Context and record lifetimes

Every thread starts with an empty context: a null session pointer and a zero parent record ID. New threads do not inherit their creator's context automatically.
To associate worker work with an existing job, the caller captures the context
and constructs a `TimingBinding` inside the worker.

The copied context initially has the same values, but subsequent changes are
local to each thread. Starting a stage saves the current context and sets its
`currentStageId` to the new stage's ID. A job is recognized by its stage category. Finish
nested stages before their parents, preferably with explicit `finish()` calls.
Repeated calls to `finish()` are harmless. With no active session, stages do
not collect records or change the context.

A context deliberately contains no thread ID: a captured context may be installed
on another thread. When a record begins, the session obtains the executing
thread's identity separately. This identity is assigned by the timing system,
not taken from an operating-system thread ID. Two workers with the same parent
and job therefore still produce distinct records:

| Record ID | Thread ID | Parent ID | Job ID |
| --- | --- | --- | --- |
| 11 | 2 | 5 | 1 |
| 12 | 3 | 5 | 1 |

Record IDs are unique within a session. Contexts and bindings borrow the session,
so workers must join before their parent stage closes and before the session is
finished or destroyed. The mutex protects record access; it does not extend the
session's lifetime or make concurrent session finalization safe.

Records remain in the session after their `TimingStage` objects are destroyed.
They refer to immutable definitions that live for the process lifetime, so reports
can still read the stage names, categories, and descriptions.

## Reporting concurrent work

Reports use recorded IDs to reconstruct parent and job relationships. They do not
need the live thread contexts. All recorded timestamps use the session's
monotonic clock, allowing intervals from different threads to be compared.

Overlapping intervals count once when measuring covered wall time. For example,
two workers running over `[0, 4)` and `[2, 6)` cover six time units, not eight.
A stage's exclusive duration subtracts the union of its children's intervals,
clipped to the stage's own interval. Command and job unaccounted durations use
the union of work intervals, excluding organizational containers and job scopes.
These are elapsed-time measurements, not CPU-time measurements.

See [compilation timing usage](../../../docs/pages/build-system.mdx#measuring-compilation-time)
and the [timing tests](../../../tests/support/timing/test_timing.cpp).
