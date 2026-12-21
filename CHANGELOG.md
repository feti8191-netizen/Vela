# Changelog

Notable changes to Vela, newest first. Dates are when the change was made
and checked (all examples, the audit suite, and the std smoke test pass
before a change is recorded here).

## v1.1.0 — 2026-12-21

First release since v1.0.0. It collects the December 2026 deep-audit
work: crash and silent-wrong-answer fixes, understandable errors,
standard-library growth, faster string building, and a full
documentation overhaul (README, TUTORIAL, SPEC, ROADMAP, explain)
with every code example run against the interpreter. Details by date
below; the entries after this section are part of v1.1.0.

### Fixed

- **Crash:** a function with a non-trailing default parameter, e.g.
  `f(a := 1, b) ==> [a, b];`, segfaulted the interpreter when a call
  omitted arguments. It now fails with a clean error — "function 'f' has
  parameter 'b' without a default after a parameter with a default —
  defaults must come last" — plus a How-to-fix hint, for named functions,
  lambdas, and named-argument calls alike.
- **Set iteration:** `repeat x in #{3, 1, 2}` yielded internal
  `[typedKey, value]` pairs (e.g. `["num\u001f1", 1]`) instead of the
  members. It now yields the member values themselves (`1`, `2`, `3`),
  from a snapshot taken before the loop, like array iteration.
  Destructuring pair members (`repeat [a, b] in #{[1, 2]}`) works too.
- **`x is any`** was always `false`; it is now always `true`, matching
  `x: any` annotations.
- **`x is Trait`** was always `false`. It is now `true` for a record
  instance whose type has a checked `impl Trait for Type` and which
  actually carries the trait methods (an instance built before the
  `impl` does not gain them, so it still answers `false`).

### Added

- This changelog.
- `examples/README.md`: an index of all 77 example files, grouped by
  topic, with how to run them.
- 19 audit checks in `audit-tests/audit_suite.vel` covering the four
  fixes above (144 checks total).

### Changed

- `examples/38_codegen_core.vel` and `examples/39_codegen_funcs.vel` no
  longer tell readers to run `vela build ...` — there is no build step;
  their headers now show the real `./vela examples/...` command.

## 2026-12-21 (earlier)

- Deep values: printing and `==` handle deeply nested and cyclic values
  without crashing or answering `false` past a depth limit.
- `match` honesty: a missing map key does not match, enum payload arity
  is exact, a name bound twice must agree, and an undefined name in a
  guard throws instead of silently skipping the arm.
- `assert(cond, "msg")` actually checks `cond` (it previously parsed as
  asserting an always-truthy tuple).
- `upper`/`lower` map Latin-1, Greek, and Cyrillic letters, not just
  ASCII. Characters whose case change is not one-to-one (ß, İ) are left
  unchanged.
- Range spread respects step and direction:
  `[...(0 to 10 by 2)]` is `[0, 2, 4, 6, 8]`.

## 2026-12-20

- "No silent wrong answers" audit: `json_stringify` no longer leaks
  internals or silently nulls functions/ranges/nan/inf; record typo
  fields and index-assignment bypasses throw; corrupt set/enum field
  writes throw; unknown type names in `is` throw instead of answering
  `false`; unknown string escapes are a parse error; bitwise operators
  require whole numbers; `sorted` rejects nan.
- Errors use a plain format — line, source line, "What happened:", and
  a best-effort "How to fix:" hint — including for errors thrown inside
  library code.
- `std/map` gained `merge`, `map_values`, `pick`, `omit`, and `invert`.

## 2026-12-18 – 2026-12-19

- `std/text` gained `title_case`, `pad_left`, and `pad_right`.

## 2026-12-17

- Fixed a parser segfault; set/`unique` membership is typed (`1` and
  `"1"` are different members); duplicate parameter names are an error;
  added `repeat (expr) times`.

## 2026-12-15

- First deep audit: critical bugs fixed across the interpreter; UTF-8
  character semantics for string length/index/slice; record construction
  checks; cyclic values print safely; circular imports are a runtime
  error.
- `std/text` gained `repeat_text`; `std/list` gained `chunks`.
