# Vela roadmap — honest status

Vela is an **interpreted** language: a C++17 bytecode VM
with transparent tree-walking fallback, a REPL, examples, and a
standard library written in Vela
itself. The goal is a serious, powerful language — not a toy. This file is
the one ordered plan; dated fix detail lives in SPEC.md (§11–§12), not here.

## Status snapshot (2026-12-26)

- Version **1.8.0** (`./vela --version`). "1.x" means the language in the
  README is implemented and exercised; it does not mean a frozen spec, a
  stable std surface, or a package ecosystem. What a future 2.0 would
  promise is not yet defined.
- **122/124 numbered examples pass** (01–65 language/std, 70–80 art,
  81–93 tensors/AI, 94–129 tools/apps/exact numbers/everyday std/set/flows/must
  snapshots/contracts/checks/bytes/net/touches/supervise/archive/frame/
  chart/yaml/toml/parallel, plus a helper module; no 66–69, no 112), including
  `45_full_language_audit.vel` printing `FULL_AUDIT_OK`.
- **83 standard-library modules** in `std/` — 839 public functions,
  each module header documenting its contract (bad input throws a
  named error; mutation is stated per function).
- SPEC.md is a **working draft**, not a complete formal specification.
- Builds on **Linux/macOS (POSIX)**; native Windows does not build yet
  (WSL is the Windows path).
- Tests today: the examples act as smoke tests, and the real
  regression gate is committed in `audit-tests/` with documented run
  commands (README Tests section), or simply `make test`:
  `audit_suite.vel` (regression checks in numbered sections),
  `std_all.vel` (behaviour checks over all 84 std modules), twelve
  `scenarios_*.vel` suites plus `vm_suite.vel` of whole small programs with exact
  expected outputs, `tools_test.sh` (formatter/build/package CLI
  behaviour in temp folders), and `vela fmt --check` over the
  project's own sources.

## Working today

- **AI stack (2026-12-23, rounds 1–2)** — native tensor type
  (broadcasting, `@` matmul incl. batched, reductions, devices),
  `std/tensor.vel` helpers, and `std/ai.vel` (169 functions):
  autograd with detach/no-grad/freeze and consumed-graph guards,
  MLP/CNN/embedding/attention/transformer/tiny-GPT/RNN/GRU layers
  with train/eval mode, own-data loaders (CSV/JSON/JSONL/TXT/
  PGM-PPM, categorical encoding, missing values, transform reuse),
  bit-exact `.vela-model` checkpoints with optimizer resume,
  schedulers/clipping/early stopping/metrics, simulation example.
  Examples 81–93 train to measured accuracy; gradients are
  finite-difference checked (scenarios_ai 136 checks). Remaining
  honestly: GPU execution **unverified on GPU hardware** (deferred
  by the user; no GPU on the dev machine), float64-only tensors
  (no dtypes/views/strides/mixed precision — native work),
  DataLoader workers/streaming, distributed training,
  double-backward, native Windows build. Conv stride/padding/
  dilation, LSTM, and int8 quantized export landed in the
  2026-12-23 grand sweep.

- **Interpreter + REPL** — `./vela file.vel [args...]`, `./vela` for the
  REPL (`.help`, `.vars`, `.type`, `.load`, `.clear`), `vela check`,
  `vela test [dir]`, `vela -e "code"`, `vela -` (stdin), shebangs,
  `--tokens`, `--version`/`-V`, `--help`/`-h`, `--` separator, exit 0/1.
  Tail calls reuse the frame (constant-stack tail recursion); regex is
  a linear-time NFA that cannot hang.
- **Distinct syntax** — `:=` fixed / `<-` changeable bindings,
  `name(params) ==> body` functions, `when`/`unless`/`until`/`loop`/
  `repeat`, pipe `|>`, maps `%{}`, sets `#{}`, string interpolation
  `${…}`, readable aliases (`and`/`or`/`not`, `stop`/`next`,
  `ask`/`say`, `is empty`, `in`).
- **Functions** — defaults, named arguments, runtime-checked type
  annotations, lambdas, closures, multi-return tuples.
- **Structured data** — records with checked fields and methods, enums
  with payloads, `match` with patterns/guards/subjectless form,
  traits/`impl`, destructuring.
- **Errors** — `try`/`catch`/`throw`, `defer`, `assert`, `try_num`;
  errors carry line + source snippet + What happened / How to fix.
- **Modules** — `import "path" as Name`, selective
  `import { f } from "path"`, bare import, caching, circular-import
  detection. Resolution is relative to the importing file, then the
  working directory, then `VELA_PATH`, then beside the `vela`
  executable (so `std/` works from any project folder).
- **Builtins** — collections, strings (UTF-8 aware), math, JSON, regex,
  hex/base64, files, environment, and process execution (`run(...)`).
- **Standard library** — 84 modules in `std/`, including web, gui,
  term, csv, date,
  hash, url, log, cli, test, stream, fs, regex, net, supervise,
  archive, frame, chart, yaml, toml, parallel, and http
  (cert-verified HTTPS and downloads shipped 2026-12-23).
- **Visual art** — `draw W by H { … }` / `canvas`, shapes, gradients,
  deterministic `noise`, `save_art` → BMP/PPM.

## Recently done

One line each; detail in SPEC §11–§12.

- 2026-12-20: silent-wrong-answer sweep — internal leaks, record typo
  fields, unknown `is` types, and truncations now clean-error with hints.
- 2026-12-21: deep values print and compare correctly; `match` requires
  present keys, exact enum arity, and agreeing duplicate bindings;
  `assert(cond, "msg")` actually asserts; range spread respects step;
  `upper`/`lower` are Unicode-aware; string building by doubling.
- 2026-12-22: crash/hang/silent-wrong sweep — `union`/`sorted`
  segfaults, range hang at 1e18, defer errors swallowed, match-pattern
  and enum named-argument typos, declaration overwriting `:=`,
  selective-import `__` leak, module error attribution, main-program
  re-execution; import search path (`VELA_PATH` + beside the binary);
  committed benchmarks; `text +=` in a loop ~11x faster. Audit suite
  195 checks in 30 sections.
- 2026-12-21 (std lock-in, Unreleased in CHANGELOG): all 33 std modules
  rewritten to one contract — named throw on bad input, no silent
  guesses, mutation stated per function; 22 functions added (191
  public total); `time.now_sec` fixed to true seconds; scenario
  suites added so std is exercised as real programs, not toy asserts.

## Plan — near, next, later

One ordered list. Each item states what "done" means so progress is
checkable, and the examples staying green is a condition of every item.

### Near (correctness and trust)

1. **Keep all examples and suites green.** (The test gate itself is
   now committed in `audit-tests/` with documented commands — see the
   status snapshot.)
   Acceptance: all numbered examples and every `audit-tests/` suite pass from
   a clean build, so a fresh clone can verify the interpreter without
   tribal knowledge.
2. **Errors like a real language, everywhere.**
   Acceptance: every parse/runtime error shows line + source snippet + a
   specific What happened / How to fix hint — no generic hints, no bare
   messages. Covered by audit-suite cases for each construct.
3. **Robustness: malformed programs always clean-error.**
   Acceptance: fuzz-style malformed inputs (deep nesting, huge values,
   bad escapes, wrong arities) exit 1 with a readable error — never a
   segfault, hang, or silent wrong answer.
4. **Clean up stale in-repo pointers.**
   Acceptance: docs, examples, and SPEC tell the same story about
   `vela build` (standalone app packaging shipped 2026-12-23).
   (Headers fixed 2026-12-21; the historical `codegen` filenames
   remain — renaming them is the open part.)
5. **SPEC accuracy vs implementation.**
   Acceptance: SPEC covers everything the interpreter does (match,
   records, enums, traits, destructuring, interpolation, modules, std
   surface); any SPEC/implementation disagreement is treated as a bug in
   one of them and fixed, not documented around.

### Next (depth)

6. **Stdlib depth.** Daily-driver text/list/map/set/math first.
   Acceptance: every std function is exercised by the suites and
   listed in the README/TUTORIAL; no undocumented module surface.
   (Largely met by the 2026-12-21 std lock-in: scenario suites cover
   every public function in real programs, and README/TUTORIAL/SPEC
   list all 831. The standing part is keeping new functions to the
   same bar.)
7. **Import ergonomics.** Done 2026-12-22: resolution is importing
   file's folder → working directory → `VELA_PATH` → beside the `vela`
   executable, so a beginner's own project folder uses `std/` without
   copying it, and the old relative behaviour is preserved. The
   standing part is keeping the rule documented in one sentence.
8. **Performance, measured.** Benchmarks committed 2026-12-22 in
   `benchmarks/` (fib, loop, maps, sort, strings) with a runner and
   dated measurements; `text +=` string building fixed under them
   (1.88 s → 0.17 s). Acceptance stands: no performance claim in docs
   without a committed benchmark that reproduces it, and profile
   dispatch/collections before/after future changes.

### Later (reach)

9. **Bytecode VM — first VM shipped 2026-12-25.** A stack-machine VM
   now runs the core language by default (slot-indexed locals,
   calls/tail calls, closures/upvalues, collections, loops, try/catch),
   with transparent per-function fallback to the tree-walker for
   exotic constructs and tree-walk subtrees inside otherwise compiled
   functions (SPEC §12.3). Differential tests compare VM and
   tree-walk output; measured speedups on the committed benchmarks
   are recorded in `benchmarks/README.md`. Remaining work is widening
   native coverage (match/comprehensions/defer/flows still fall back
   or tree-walk as subtrees) and further profiling. This is still
   interpretation — it does not reopen native compilation.
10. **Tooling depth.** Formatter, `vela check`, LSP, debugger, and
    profiler shipped 2026-12-23; deepen them (LSP completion/rename,
    module-aware debugging, AST-level formatting). Acceptance: each
    tool runs on the full examples tree and reports cleanly.
11. **Windows-native build.** Remove or shim the POSIX-only APIs.
    Acceptance: builds and passes the examples on native Windows, not
    only WSL.
12. **Versioning policy.** Define what 1.1 / 2.0 promise (language
    stability, std stability, deprecation). Acceptance: the policy is
    written here before the next version bump.

## Decided against (for now)

| Item | Decision |
|------|----------|
| Native compile step | Not planned — Vela is interpreted by design. `vela build` packages a standalone app (interpreter + program, shipped 2026-12-23); it is not native compilation. |
| GPU programming | Deferred by the user (2026-12-23); an OpenCL backend exists behind `tensor(..., "gpu")` but GPU execution is **unverified on GPU hardware** — never claim it works until it runs there |

## Not yet (undecided — trigger in parentheses)

| Item | Status |
|------|--------|
| Package manager | Local manifest + fetch + local registry index with version solving shipped 2026-12-23; no hosted central registry yet |
| Debugger / profiler | Profiler + CLI debugger shipped 2026-12-23 (`vela debug --break N`, step/next/locals/stack; main file) |
| Concurrency — async, channels, threads | Cooperative tasks, channels and timer event loop (`after`/`every`/`run_loop`) shipped 2026-12-23; no preemptive parallel threads yet (shared interpreter state makes them unsafe today) |
| HTTPS / TLS | Shipped 2026-12-23 (cert-verified HTTPS + downloads with progress/resume/sha256) |
| FFI to native libraries | Shipped: `borrow "m" as M { sqrt(x: num): num; }` with explicit num/int(64-bit)/str/bytes/void signatures, at most 8 params; no pointers/variadics/structs/callbacks; C-int functions and Windows pending (SPEC §9.1) |
| Full formal SPEC for every edge | In progress as a draft (`SPEC.md`); see Near item 5 |

## Source layout — section modules (QA-03, external audit 2026-12-25)

Split done 2026-12-26 (v1.7.0 finisher): the former single
`vela.cpp` (~30k lines) is partitioned move-only into logical
section modules under `src/` — `common`, `lexer`, `values`, `ast`,
`interp`, `tensor`, `eval`, `exec`, `ffi`, `interpreter`, `vm`,
`art`, `regex`, `sha256`, `archive`, `parallel`, `builtins`,
`parser`, `modules`, `cli`, `formatter`, `build`, `namecheck`,
`lsp`, `contracts`, `main` — which `vela.cpp` includes in
dependency order. Concatenating the modules reproduces the old file
byte for byte apart from the header comment, and the full gate ran
green before and after, so the split itself changed no behaviour.
Honest limit: this is a unity build (one translation unit), not yet
separate `.cpp` translation units — most helpers have internal
linkage (`static`, anonymous namespaces) and declarations are
order-dependent, so a multi-TU split needs a declaration/header
pass first. That is the remaining QA-03 step, to be done the same
way: move-only, gate green before and after. One `g++` command
still builds Vela anywhere, and `vela build` still copies the
single executable.

## Honest limits (today)

- Interpreted bytecode VM with tree-walking fallback: `vela build`
  packages a standalone app but does not compile to native code, and
  exotic constructs still tree-walk, so performance is bounded
  accordingly. There is no persistent bytecode file format.
- Cooperative tasks + timer event loop only; no preemptive parallel threads.
- No hosted registry yet. FFI shipped as `borrow` (explicit signatures only). Formatter, profiler, LSP, debugger,
  local packages with registry solving, and HTTPS shipped 2026-12-23.
- Plain numbers are doubles; `123n` bigint and `12.30d` decimal are
  exact. Recursion is
  capped at call depth 2000 with a clean error, but tail calls run
  in constant stack.
- Cycle collector shipped 2026-12-23 (`gc_collect()`/`gc_stats()`).
- POSIX build only (Linux/macOS/WSL); no native Windows build.
- Imports resolve beside the importing file, then the working
  directory, then `VELA_PATH`, then beside the executable; `std/` is
  not embedded in the binary, it must sit beside it.

## Design boundary

Vela runs by interpreting source. OS access is through **explicit
builtins** (files, env, processes) — intentional for a readable,
scripting-oriented language. The sharp edge of that choice: `run(...)`
executes shell commands, so a `.vel` program is exactly as trusted as a
shell script. Only run Vela programs you trust, and expect the same of
anyone you share them with.
