# Vela roadmap — honest status

Vela is an **interpreted** language with a C++17 tree-walking implementation, REPL, examples, and a growing standard library.

## Working today

- **Visual art:** `canvas`, shapes, `save_art` → BMP/PPM

- Distinct syntax and full interpreter (`./vela`, `./vela file.vel`)
- Bindings (`:=` / `<-`), control flow, functions, data structures
- Match, records, enums, modules, readable aliases (`and`/`or`/`stop`/`next`/…)
- File and process builtins, many collection helpers
- Examples including `45_full_language_audit.vel`

## Explicitly out of scope (for now)

| Item | Status |
|------|--------|
| `vela build` / native compile step | **Removed** — language is interpreted by design |
| GPU programming | Out of scope |
| Package manager | Open |
| Full formal SPEC for every edge | Draft (`SPEC.md`) |
| Debugger / profiler | Open |
| Heavy concurrency (async/channels) | Open |

## Near-term priority

1. Keep all `examples/` green on the interpreter  
2. Clearer errors across more constructs  
3. Grow `std/` modules  
4. Widen automated tests when present  
5. SPEC accuracy vs implementation  

## Design boundary

Vela runs by interpreting source. OS access is through **explicit builtins** (files, env, processes). That is intentional for a readable scripting-oriented language.

## Toward a powerful language (2026-12-20)

Goal: a serious, powerful language — not a toy. Milestones, in order:

1. **Errors like a real language** — line + source snippet + specific hints on
   every parse/runtime error. (In progress: runtime errors no longer carry the
   generic parse hint; `+` errors name both operand types.)
2. **SPEC completion** — SPEC.md must cover everything the interpreter does
   (match, records, enums, traits, destructuring, interpolation, modules,
   std surface). Implementation/SPEC disagreement is a bug in one of them.
3. **Performance** — profile dispatch/collections/strings, benchmark real
   programs (fib, sort, string building, map-heavy) before/after every change.
   Tree-walking is the ceiling; a **bytecode VM** is the milestone that lifts it.
4. **Stdlib depth** — daily-driver text/list/map/set/math, every function
   tested in the audit suite and documented.
5. **Tooling** — formatter, `vela check`, editor/LSP support, package manager.
6. **Robustness** — malformed programs always clean-error; never segfault/hang.
   (2026-12-20 evening: silent-wrong-answer sweep — JSON internal-key leaks,
   record typo fields, unknown `is` types, string/bitwise/sorted truncation
   all now clean errors with hints; see SPEC §11.)
   (2026-12-21: deep values no longer crash printing or lie in `==`;
   match patterns require present keys/exact enum arity/agreeing
   duplicate bindings and guard mistakes surface; `assert(cond, "msg")`
   actually asserts; range spread respects step; upper/lower are
   Unicode-aware; string building ~5x faster, repeat_text by doubling.
   See SPEC §12.)
