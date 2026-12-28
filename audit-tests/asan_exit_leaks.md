# ASan exit leaks — regression note (2026-12-28, Group A)

## What was wrong

LeakSanitizer (`ASAN_OPTIONS=detect_leaks=1`) reported the
interpreter's own graph as leaked at normal exit. Measured with
the pre-fix ASan binary in this tree (v1.7.0 build):

| program | leaked |
|---|---|
| `f(x) ==> x + 1; print(f(41));` | ~150–220 KB (builtins env entries alone: 69,768 B; 281 `NativeFunction` objects: 38,216 B) |
| `record Point { x: num, y: num }` + one instance | 149,612 B in 650 allocations |
| `a := [1, 2]; a[0] <- a;` (self-cycle only) | 264 B in 3 allocations |
| `examples/01_hello.vel` (no function/record/import) | clean |
| named function + `exit(0)` | clean (graph still reachable at `std::exit`) |

Root causes, all in the memory/GC layer:

1. No final collect. The global env holds every named function and
   each function closes over that env; module envs do the same.
   The cycle is reachable for the whole run, so trial deletion
   correctly kept it — and after `~Interpreter` nobody collected.
2. Uncounted GC edges made targets look externally rooted even to
   a hypothetical final `gcCollect()`: `RecordType::declEnv`,
   trait default methods, and pooled frame envs
   (`Function::frameCache`) were held but not counted in
   `gcEdgesOf`. AST slot caches (`VarExpr`/`AssignExpr`
   `cacheEnv`/`cacheOwner`) and VM field caches still are — see
   "Remaining" below.
3. An env nobody captured is never GC-registered, so a top-level
   record with no function anywhere
   (global → `recordDecls` → `RecordType` → `declEnv` → global,
   builtins env as parent) was invisible to the collector.

This is why `.github/workflows/sanitizers.yml` ran with
`detect_leaks=0` ("~0.5 MB in ~3.2k allocations on
examples/01_hello.vel with the v1.7.0 ASan build" — hello itself
was clean in this environment; any named function, record, or std
import was not).

## Fix (src/ast.hpp, src/interp.hpp only)

- `gcEdgesOf` now counts `RecordType::declEnv`, trait
  `defaultFn`s, and pooled frame envs (holder-deduped like the
  existing record-method edges).
- `gcBreakObject()` factored out of `gcCollect()`; new
  `gcShutdownCollect()` breaks every registered object and drops
  the registry buffer. It runs only from the **last**
  interpreter's destructor (`gcLiveInterpreters` count), after
  that interpreter releases its roots (global/builtins/module
  envs, record registry, callbacks, timers, channels, tasks,
  defers, pending checks) and this thread's value stashes
  (`returnValue`, tail-call stash, call/error stacks).
- While another interpreter is alive (REPL `.clear`
  copy-assignment temporary, a probe interpreter), the destructor
  runs only ordinary `gcCollect()` and never clears env contents
  it shares with the live interpreter.
- Last-interpreter destructor also breaks `RecordType::declEnv`
  via `recordByToken` (covers records declared in uncaptured
  block envs) and clears owned global/module/builtins env
  contents (covers the unregistered-env cycle in cause 3).

## Verified after the fix (fresh `make asan`, Vela 1.9.0 integrator pass)

`ASAN_OPTIONS=detect_leaks=1`, all exit 0 with no leak report:
`examples/01_hello.vel`, named-function probe, self-cycle probe,
record probe, block-scoped record probe,
`examples/31_traits_impl.vel`, `examples/34_std_modules.vel`
(std imports), closure-counter probe, `exit(0)` probe, REPL
session including `.clear` (old name gone, new function works),
`audit-tests/scenarios_round3.vel` (50 checks),
`audit-tests/scenarios_round6_a.vel` (30 checks),
`examples/45_full_language_audit.vel`, `examples/81_tensors.vel`.

Normal build: `audit-tests/audit_suite.vel` 486 checks passed,
scenarios_round3 50, scenarios_round6_a 30.

Not clean, unrelated and pre-existing in this environment:
`./vela-asan audit-tests/audit_suite.vel` aborts in the
deep-recursion check with ASan's `__asan_handle_no_return`
false positive on the custom 256 MB pthread stack
(`sigaltstack` stack-buffer-overflow, sanitizers issue 189;
the warning line says so). It reproduces with the CI options
(`detect_leaks=0`) too, so it is not a leak-detection or
Group A regression. The normal binary passes the suite.

## Remaining (known, bounded, not exit leaks)

- AST slot caches and VM field caches hold strong env/map
  references the trial-deletion counter cannot see, so a dropped
  cycle whose env is the last cached one can survive a mid-run
  `gc_collect()` until the AST/chunk dies. Bounded by one cache
  entry per node/site; the shutdown collect frees it at exit.
  Making the slot caches weak is the principled fix but touches
  `src/eval.hpp` (their only consumer) — left for the integrator.
- VM pooled frames (`framePool` in src/vm.hpp) keep the last
  call's `slots` values until thread exit; retention during the
  run, freed with the thread, not an exit leak.
- Process-lifetime globals (`g_sourceLines`, annotation guards,
  art canvas, dlopen handles) are still reachable at exit, which
  LSan does not report; they are not leaks.

## Regression gate suggestion

Integrator pass (1.9.0): `.github/workflows/sanitizers.yml` now
runs `detect_leaks=1` for the version + smoke-example steps, with
the audit-suite step overriding back to `detect_leaks=0` (its
deep-recursion check trips the false positive above). Local
1.9.0 probes with `detect_leaks=1` were clean: 01_hello,
31_traits_impl, 34_std_modules, 45_full_language_audit,
81_tensors, 133_harbour_ledger, named-function + self-cycle
probe. `scenarios_round7_d.vel` under ASan reproduces the same
documented false positive (not a leak); the normal binary passes
it (85 checks).
