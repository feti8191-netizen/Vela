# Changelog

Notable changes to Vela, newest first. Dates are when the change was made
and checked (all examples, the audit suite, the std behaviour suite, and
the scenario suites pass before a change is recorded here).

## Unreleased — 2026-12-28 nightly

- **REPL continuation covers every bracket**: a list, call, map or
  set split across lines — or an expression ending in an operator —
  now waits for the rest (`...>` prompt) instead of running
  half-typed and erroring; only `{` blocks continued before.
  Brackets inside strings and comments never count (the real lexer
  decides), and input ending mid-entry surfaces the error instead of
  vanishing silently. Pinned in `audit-tests/tools_test.sh`.
- ROADMAP/README stale lines corrected (848 std functions, separate
  translation units since v1.8.0, current FFI surface).

## v1.10.0 — 2026-12-28

- **Real-world report round**: raw strings no longer interpolate;
  Unicode case mapping is one-to-one and never corrupts invalid
  UTF-8; `ord`/`trim` Unicode-correct; string indexing O(1) via
  lazy offset cache (~70x on 8k indexed pass); unknown enum
  variants in `match` error; decimal negative powers exact;
  fractional whole-number arguments consistently throw;
  `set_max_depth` cap 4000 documented; `call_depth()` 0 at top;
  NaN rejected from sets; `map_delete` added (848 functions);
  mutable locals may shadow builtins inside functions; extra
  arguments rejected; flow pulls ~15x faster; VM materializes
  only referenced locals; outer `try` no longer disables tail
  calls; error caret at failing expression; SPEC examples run
  as tests; reserved-name errors helpful; `min`/`max` variadic;
  collections/JSON performance improved.

## v1.9.0 — 2026-12-28

- **std/docs + std/coverage** (86 modules, 847 public functions;
  examples 130–133, 128 numbered examples): documentation site
  generated from the std module headers and SPEC
  (`projects/docs-site`), line coverage over the debugger
  (`projects/coverage`), a reference package-registry server in
  Vela (`projects/registry-server`, example 130), and example 133
  `133_harbour_ledger.vel`, one whole program combining exact
  money, enum orders, flows, graph routes, glob filing and CSV.
  `std_all` now exercises all 86 modules, docs and coverage
  included.
- **ASan exit leaks fixed**: the interpreter's own graph no longer
  leaks at normal exit under LeakSanitizer
  (`detect_leaks=1` clean on the probe set; see
  `audit-tests/asan_exit_leaks.md`). Sanitizer CI now gates exit
  leaks on its smoke examples.
- **json_parse rejects duplicate object keys**, naming the key —
  the same rule map literals and the yaml/toml/ini parsers already
  enforced; it used to silently keep the last value.
- **Plain arity errors for math builtins**: `round(x, 2)` now says
  `round expects 1 argument, got 2` and points at
  `Math.round_to(x, 2)` instead of a misleading type message.
- **CI workflows**: Linux full gate, macOS build+smoke, Windows
  mingw build+smoke (MSVC manual probe, not claimed), sanitizers,
  docs-site generation, and an honest GPU/OpenCL-via-pocl probe
  that does not claim real-GPU proof.
- **Round-7 adversarial scenarios** (`scenarios_round7_d.vel`)
  wired into `make test`.

## v1.8.0 — 2026-12-26

- **Separate translation units**: unity build split into 14 TUs
  (`src/vela.hpp` shared declarations, inline shared state, object
  build with header deps); incremental rebuilds touch one unit.
- **FFI deeper** (example 128): variadic `rest` tails, nested/array
  shapes to 128 bytes, exact x86-64 SysV/Win64 ABI dispatch,
  Windows `LoadLibrary` borrow shim (compile-guarded, unproven on
  Windows hardware).
- **Unicode regex**: `\d` is Unicode Nd, `\s` is Unicode White_Space.
- **Contract checker deeper**: loop invariants, record field ranges,
  transitive needs/promises propagation in `vela check`.
- **Hosted registry client**: `VELA_REGISTRY` https index/artifacts,
  mandatory sha256, publish protocol proven against a local server;
  no central registry is claimed.
- **std/markdown** (84 modules, 839 public functions, example 129;
  124 numbered examples).
- **VM fused local-const superinstructions**: fib 0.138s -> 0.117s,
  tail 0.078s -> 0.069s (best-of-3, same machine).

## v1.7.0 — 2026-12-26

- **borrow callbacks + shapes + int32** (example 127): `fn(*int, *int):
  int32` callback parameters proven against libc `qsort`; `shape { ... }`
  structs by value (<=16 bytes) proven against `div`/`ldiv`/`cabs`;
  `arr<int>`/`arr<int32>`/`arr<num>` copy-in/copy-back parameters;
  `int32` range-checked everywhere. Callback errors are latched and
  re-thrown after the C call returns; callbacks live only for the
  duration of the borrowed call, on the calling thread.
- **Fixed std/parallel hang** with default workers: the parent could
  reap a worker before its pipes hit EOF and then wait forever (and
  `timeout_ms` could not rescue it). Reaped workers are now drained
  and closed; regression stress runs the default map 20 times.
- **Program arguments are never hijacked**: once the program file is
  named, every following argument belongs to the program
  (`vela prog.vel --help` passes `--help` to `args()`); interpreter
  flags count only before the file or before `--`.
- **SQLite type fidelity**: bigint binds as exact int64 (no silent
  TEXT in untyped columns), bytes bind/read as BLOB, bool as 1/0;
  bigint past int64, decimal, and NaN/inf parameters are named errors
  instead of silent TEXT/NULL rounding.
- **Missing module members error**: `Heap.make` throws naming the
  module and suggesting `make_heap`; `Heap?.make` still answers nil
  and plain maps still answer nil for missing keys.
- **Annotation guards**: `arr<num>`/`map<str, num>`/`set<str>` (and
  nested forms) now guard later mutation — push, index/field/slice
  assignment, `set_add`, through aliases and parameters — not only
  the value present at binding.
- **VM/no-vm error agreement**: `a := [0]; a <- a + a;` reports the
  operator error on both engines.
- **Source hygiene**: invalid UTF-8 anywhere in source (strings and
  comments included) is a clean named error; absurd nesting reports
  "nested too deeply" with a truncated source line; regex `\w`/`\W`
  are Unicode (letters, marks, numbers, connector punctuation).
  Regex `\d`/`\s` remain ASCII.
- **`vela check` contract intervals**: relational needs
  (`amount <= balance`), `in (a through b)` ranges, named-argument
  and default call sites, linear return forms
  (`answer == balance - amount`), interprocedural promise intervals,
  record `always` contradictions — with invalidation after branches,
  loops, calls, and assignment expressions so sound code stays
  silent (examples warn only where they deliberately break a clause).
- **Package coherence** (audit S2): `pkg add <name> <local-path>` now
  installs into `packages/<name>` like every other form, so
  `import "<name>"`, `remove`, `update`, `list` and `audit` all see
  it; registry/git adds record the direct dependency in `vela.toml`;
  publish writes registry-relative artifact paths (a registry works
  from any cwd) and never packs `packages/`/the registry itself;
  `pkg list` lists dependencies instead of dumping `vela.toml`;
  `pkg audit` verifies the installed tree against `vela.lock`/the
  published artifact, so tampering under `packages/` fails audit.
- **`vela check` severities + names** (audit S8): warnings
  (unreachable arms, contract clauses) exit 0, `--strict` fails them;
  undefined variables and `:=` redeclaration are errors, with
  forward references from function bodies and bare imports left
  alone. The LSP publishes the same diagnostics. Fixed a contract
  analyzer stack overflow on `a or b` that crashed `vela check` on
  the project's own std sources; check over std+examples is gated.
- **Docs counts recounted** (audit S5): 83 modules, 831 public
  functions, 122 numbered examples, version 1.7.0 everywhere
  (README/SPEC/TUTORIAL/ROADMAP/examples index; `supervise.run_guarded`
  and the wav/image/cron/i18n tutorial rows restored), with
  `audit-tests/docs_check.py` in `make test` recounting from source.
- **CLI minors** (audit S10): `--tokens -e`, per-subcommand
  `--help` exit 0, `fmt` normalizes space before `;`,
  `upper("ß")` is `"SS"`, `1 in 1 through 5` parses without
  parentheses, REPL `:help`, and the web server refuses header
  blocks over 64 KiB with 431 (body cap 16 MiB, 10 s deadline).
- **Source split** (QA-03): see ROADMAP "Source layout" — `src/`
  modules, move-only, full gate before/after.
- **VM speed**: discarded assign-op results no longer copy the value
  (string append `t += ...` / `t <- t + ...` is linear again),
  numeric assign-op/binary fast paths run in place, and number
  printing uses `to_chars`.

## v1.6.0 — 2026-12-26

- New std modules: wav, image, cron, i18n (83 modules, 831 functions,
  examples 123-126; 121 numbered examples).
- Supervise.run_guarded: isolated worker with watchdog timeout kill
  and restart-with-backoff for hung workers.
- Fixed VM segfault at deep closure call chains: interpreter runs on
  a 256 MB stack thread so the call-depth guard throws cleanly.
- Fixed touches bypass: borrow (FFI) now counts as files+net.
- Fixed FFI int silently mangling out-of-int64 bigint: range error.
- Windows/GPU code-ready: _WIN32 include guards, VELA_NO_GPU no
  longer disables TLS/GUI/SQLite, GPU CPU-device opt-in
  (VELA_GPU_ALLOW_CPU=1, labelled opencl-cpu), Makefile windows target.
- VM string fast path (append/compare in place).
- Docs contradictions fixed (counts, hex literals, module tables).

## v1.5.0 — 2026-12-26

- **`std/archive`** (10 functions): ZIP create/list/read/extract and
  gzip, traversal-safe; reads deflate archives from other tools.
- **`std/frame`** (19), **`std/chart`** (6, SVG), **`std/yaml`** (2),
  **`std/toml`** (2), **`std/parallel`** (2, isolated forked workers,
  deterministic ordered results). Std is now 79 modules, 767 public
  functions; examples 118–122 cover the new surface.
- **`vela pkg publish|audit`**: deterministic local-registry
  artifacts with SHA-256 in the index, hash-verified safe install,
  and audit of index/artifacts/lock. No hosted registry is faked.
- **Cycle collector shared-cell fix**: closures sharing one VM cell
  (a data loader's `batch`/`reset`) no longer overcount internal
  references and clear a live map; example 93 passes on the VM again,
  regression-pinned in the VM suite.
- **`vela check` static contract warnings**: constant/range-decidable
  `needs`/`promises` problems (always-false/true, contradictory
  ranges, provable call-site and return violations) warn without
  running the program; runtime enforcement is unchanged.

## v1.4.0 — 2026-12-25

Language-research round plus std/tools/docs audits. Ideas researched
across Rattle, Gleam, Roc, Mojo, Zig, Carbon, Vale, Hylo, Rust, Go,
Python, Ruby, JS, C/C++, SQL, Lua, Elixir — rebuilt in exact Vela
words, nothing borrowed as spelling. Gate: audit suite 486, std
146 checks across 71 modules (703 public functions), all 108
numbered examples, scenario suites, tools tests, formatter check,
and a 1000-program fuzz with no crashes.

- **Contracts** (Rattle): `needs` / `promises answer ...` with
  caller/function blame, record `always` invariants with rollback.
- **Effects**: `touches files, net` / `touches nothing` declarations
  on functions, lambdas, methods, trait signatures, and flows —
  checked transitively at definition where statically visible, with
  a runtime backstop for dynamic calls. Undeclared means unchecked.
- **`std/net`**: TCP client/server (`listen`/`accept`/`connect`/
  `send_line`/`recv_line`/`serve`), UDP packets, DNS `lookup`, and
  a websocket client (`ws://` and cert-verified `wss://`, fragments
  joined, pings answered), all with explicit millisecond timeouts.
- **`std/supervise`**: restart failing work with doubling backoff
  and `max_restarts`; `watch` runs children as cooperative tasks,
  restarting only the failed one (`one_for_one`) or all
  (`one_for_all`).
- **`defer when failed/done`** (Zig) + top-level defer runs.
- **Inline `check "name" { }` blocks** (Zig), run by vela test.
- **`match` exhaustiveness** naming missing variants, or-patterns,
  range patterns `0 through 89`, unreachable-arm diagnostics.
- **Trait default methods**, checked impl signatures, limited
  `Plus` operator trait for same-record `a + b`.
- **Destructuring defaults**, map spread, interpolation format
  specs exact for decimal/bigint, `peek` debugging.
- **`must` Result propagation** (Rust `?` / Gleam `use`, in Vela
  words): `x := must fallible();` unwraps ok or returns the err from
  the enclosing function at once — rest of the expression included,
  defers as for a plain return, `try`/`catch` does not catch it.
  Contextual word: a variable named `must` keeps working.
- **Richer type annotations**: `arr<num>`, `map<str, num>`,
  `set<str>`, `num?`, `num | str`, nested (`map<str, arr<num?>>`),
  checked deeply in variables, parameters, returns, and record
  fields, with errors naming the exact element/key/member.
- **Flows** (lazy generators): `flow name(params) { give value; }`
  — calling answers a lazy single-use flow value; `repeat`,
  comprehensions, spreads, `flow.next()`/`close()`/`done`, and
  `map`/`filter`/`reduce`/`sum`/`sorted`/`any`/`all` pull it one
  value at a time. `defer` cleanup on exhaustion, early stop, close,
  consumer error, and body failure; reuse is an honest error.
  Example 111, SPEC §6.7.
- **std/each + std/cache** (71 modules, 703 functions).
- Examples 108-113 (108 numbered).

### Deep session (same release)

- **Bytecode VM**: a stack-machine VM now runs the core language by
  default, with slot-indexed locals, calls/tail calls,
  closures/upvalues, collections, loops, and try/catch compiled
  natively; exotic constructs fall back transparently per function
  or run as tree-walk subtrees inside compiled functions
  (`--no-vm` / `VELA_VM=0` selects pure tree-walking, `--vm-stats`
  reports compile/fallback counts; SPEC §12.3). Differential VM vs
  tree-walk tests are in the gate (`audit-tests/vm_test.sh`), and
  the committed benchmarks measured 1.07x–1.47x faster than the
  pre-VM binary on the shared Linux VM (`benchmarks/README.md`).
- **Defer + return fixed**: a function called from a `defer` while
  the enclosing return was pending used to see that pending return,
  stop after its first statement, answer the outer function's
  return value, and leave the outer function answering `nil`
  (`defer print(g()); -> 1;` printed `1` and answered `nil`). The
  pending return is now saved/restored around every defer.
- **Tail calls ~23x faster**: the trampoline no longer throws a C++
  exception per hop (100,000 tail calls: ~2.05 s → ~0.09 s user
  time, same machine/conditions; `benchmarks/bench_tail.vel`).
  Semantics unchanged: defers run per frame, return types and
  `promises` still bind the final answer, errors leave no stale
  tail call behind.
- **Two std modules** (71 total, 703 public functions): `each`
  (enumerable `keep`/`map_by`/`sum_by`/`tally_by`/`take_while`/
  `flat_map`/`scan`) and `cache` (bounded LRU cache with
  `get_or`, promotion on hit, least-recently-used eviction).

- **Sets hold snapshots**: a member is copied when it goes in and
  copied again when it comes out (`repeat`, comprehensions, `[...s]`,
  `keys`/`values`), so mutating a list after putting it in a set no
  longer leaves the set printing one thing and answering membership
  for another (`xs <- [1, 2]; s := #{xs}; push(xs, 3);` keeps
  `s` as `#{[1, 2]}`). Spread over a set (`[...s]`) now works like
  `repeat x in s` already did.
- **Mixed plain/bigint division never truncates silently**:
  `10 / 4n` and `10n / 4` are `2.5` (a plain side means a plain
  answer, like `10 / 4`); `10n / 4n` stays the exact truncating
  quotient `2n`, and mixed `%` stays exact. SPEC §2.2 spells the
  rule out.
- **Decimal/plain twins are one set member**: `#{2.5, 2.5d}` has one
  member and `2.5 in #{2.5d}` is true, matching `2.5 == 2.5d`
  (`unique` agrees).
- **Docs counts corrected**: README/examples index said 98 numbered
  examples (103 ship, with new `107_set_snapshots.vel`); TUTORIAL test
  counts and SPEC's stale set/truthiness limits brought current.
  Audit suite 283 → 291 checks.

- **Exact integer literals**: an integer literal past 2^53 is an
  exact bigint by itself (`9007199254740993` means itself, hex and
  binary included), never a silently rounded double; a decimal
  point or exponent still means a plain double. `std/chunk` sizes
  accept bigint counts.
- **`std/each` accepts flows**: `keep`/`map_by`/`sum_by`/`tally_by`/
  `take_while`/`flat_map`/`scan` pull a flow one value at a time
  (an endless flow works with `take_while`); `flat_map` answers may
  be flows too.
- **`env.set` contract pinned**: stores `str(value)` for this
  process only (`nil` becomes the text `"nil"`, no unset); a NUL
  byte in name or value throws instead of silently truncating at
  the operating-system boundary (native `getenv`/`setenv` too).
- **`http.download` sha256 mismatch deletes the bad file** before
  throwing, so corrupt bytes never sit at the target path looking
  like a finished download.
- **`AI.where_var` true/false masks work**, and bad masks throw an
  error naming `where_var` instead of a bare `tensor(...)`
  complaint; mask entries outside 0/1 throw.
- **Dataset makers reject empty shapes** (`AI.blobs(3, 0)` and
  friends throw a named error; empty-dimension tensor broadcast
  stays empty instead of crashing) — regression-pinned in std_all
  and scenarios_ai.
- Docs counts corrected to 108 numbered examples; version 1.4.0.

## v1.3.1 — 2026-12-25

Audit-response release. An external audit of v1.2.0 reported 59
findings (5 critical, 14 high, 21 medium, 19 low). Every finding was
reproduced against the current tree, fixed at root cause, and pinned
with regression checks — except QA-03 (splitting the single source
file), whose move-only split plan is documented in ROADMAP.md.
Categories: security/data safety, crashes/process control, language
correctness, built-ins/std, CLI tools, documentation, samples.

### Fixed (external audit, 2026-12-25)

- **Web server hardening**: a reset connection no longer kills the
  server (SIGPIPE), idle/slow clients are polled concurrently with an
  overall request deadline and send timeout, truncated bodies are
  refused, 500 responses no longer leak internal details, and static
  file serving never serves dotfiles (`.env`, `.git/...`).
- **`vela build`** refuses to overwrite its source, any bundled
  import, the icon, or the vela executable, and writes through a
  temporary file renamed into place.
- **`fs.remove_tree`** is native: symlinks are removed as links
  (targets never touched) and roots/current/home folders are refused
  however the path is spelled. `fs.walk` no longer descends through
  symlinked folders.
- **Packages**: every package name (typed, registry, dependency,
  lockfile) is validated as one path component; plain `http://`
  sources are refused, archive downloads are https-only (redirects
  included) and their SHA-256 is recorded in `vela.lock`; a planted
  `./registry` folder is no longer picked up automatically;
  `git clone` is called with `--`.
- **`hash.token`** packs full 6-bit characters from OS randomness
  (32 chars = 192 bits; the old byte-to-text route halved entropy).
- **Imports**: a `std/` folder in the current directory can no longer
  shadow the real standard library beside the executable.
- **`sqlite_exec`** with `?` parameters runs exactly one statement
  and throws on a smuggled second statement before executing
  anything; multi-statement without parameters is documented.

- **Crashes**: recursive default arguments, deeply nested regex,
  50,000 chained `else when`, nested interpolation, and malformed
  language-server input are clean errors, never segfaults.
  `run_argv` cannot kill the interpreter and honors its timeout.
- **Language**: interpolation rejects extra text instead of
  discarding it; `match` guards only skip arms on typed mismatches,
  real errors surface; records and enums are scoped per module/scope;
  a variable named `set` no longer breaks set literals; UTF-8 BOM
  files load; printed numbers round-trip; duplicate map keys throw.
- **Std**: CSV BOM, web form UTF-8 decoding, truncated HTTP
  responses/downloads throw, `run()` keeps NUL bytes, long `sleep`
  no longer wraps, reading a folder throws, `http.post` no longer
  mutates caller options, `web.fill` accepts literal `}}`, HEAD
  responses carry no body, `script_dir()` added.
- **Tools**: `vela fmt` can never change string contents (token
  safety net) and writes atomically; `vela build` bundles selective
  imports fully and accepts shebang scripts; `pkg remove` validates
  names; `--help` complete; `make test` and `make asan` added;
  all 179 project sources are fmt-clean.
- **Docs**: SPEC/README tables completed (69 modules, 685 exports),
  stale statements removed, test-coverage claims made honest.

## v1.3.0 — 2026-12-24

The challenge release: a bug swarm hunted every corner, 19 real bugs
fixed at root cause (nested tensor assignment, regex Unicode,
deadlocked-task hang, URL encode/parse, record/trait scope leaks,
impl field clash, enum/trait annotations, qualified `is`, record
equality, duplicate impl methods, enum payload key leak, internal
token leaks, interpolation comments, empty-tensor reductions, CSV
NaN, stack traces, and more), performance work (fib(25) ~22x faster
measured; bytecode VM is the next milestone toward 100x), and
expansion wave 1 below.

Expansion wave 1 (2026-12-24 night): a lot of new things, in Vela's
own words. Gate numbers in the release report.

### Added

- **Comprehensions**: `[x * x repeat x in 1 through 10 when x % 2 == 0]`,
  map `%{u.id: u repeat u in users}`, set `#{t repeat u in users repeat t in u.tags}`.
  Multiple clauses, per-clause guards, repeat-identical sources.
- **Record defaults + spread**: `record User { name: str, role: str := "member" }`,
  `new User{...ada, role: "admin"}` copy-with-changes (shallow,
  original untouched, wrong-record spread throws).
- **Literals**: `raw"C:\path"`, `0xFF`, `0b1010`, `1_000_000`,
  `0x10n` exact hex bigint.
- **Shorthand + short imports**: `new Point{x, y}`, `%{x, y}`,
  `import "money" as Money;`.
- **Eight std modules** (69 total, 685 public functions): `money`,
  `duration`, `validate`, `geo`, `template`, `diff`, `glob`,
  `unicode`. Examples 103–106, audit section 35.


Deep session (2026-12-24 evening): no silent wrong answers, round two.
Probing found real holes the SPEC's own defect list still named, plus
two it did not (pipes, duplicate members). Gate: audit 226/226 in 33
sections, 98/98 numbered examples, std_all 116/61, scenarios 895.

### Fixed

- **Named arguments on method calls** forgot the receiver:
  `box.add(k := 5)` threw "missing argument 'self'". It now binds
  `self` from the receiver, like the positional form always did.
- **Pipes** treated named arguments positionally (reordered names
  silently swapped values) and never expanded spreads
  (`1 |> total(...[2, 3])` miscounted). A piped call now goes
  through the same argument binding as a normal call.
- **`group_by` merged different kinds**: grouping by `str(key)` put
  the number `1` and the text `"1"` in one group. Keys are now typed
  labels like std/bag (`"num:1"`, `"str:1"`, `"bool:true"`, `"nil:"`);
  a list/map/set/function key throws instead of printing a fake name.
  Example 16's output changes accordingly (`"str:even"`).
- **Range printing hid the step**: `str(0 to 10 by 2)` was
  `"<range 0 to 10>"` and fractional bounds truncated. It now prints
  the real bounds and step.
- **Interpolation could not contain a string**: `"${"in"}"` was a
  parse error. Strings (even nested interpolation) now work inside
  `${ }`; an empty `${ }` errors clearly on the string's line.
- **Fractional counts silently truncated**: slice bounds/step,
  `substr`, `gcd`/`lcm`, `is_prime`, and `windows` size now throw
  "must be a whole number" like indexing and `chunks` already did.
- **`exit("x")` exited 0** and `exit(2.9)` truncated; the code must
  now be a whole number 0–255. Core `sleep(-1)` throws instead of
  doing nothing (std/time's wrappers keep their documented no-op).
- **Duplicate members** in one record/enum/trait declaration
  (two fields, variants, or methods with one name) now throw
  instead of the second silently replacing the first.
- The unterminated-string hint no longer claims strings cannot span
  lines (they can). SPEC §15's defect list was cleaned of entries
  already fixed (marker leaks, top-level defer, native named
  arguments, native arity) so it only names real remaining defects.

### Added

- Example 102 (`102_honest_answers.vel`): a harbour shop tally using
  named-arg methods/pipes, typed `group_by` keys, range step
  printing, and strings inside interpolation together.
- Audit section 33 pinning every fix above.

## v1.2.0 — 2026-12-24

Release collecting the 2026-12-23 rounds since v1.1.0: native tensors
and the `std/ai.vel` training library (autograd, CNN/RNN/LSTM/
transformer/tiny GPT, own-data CSV/JSON/TXT training, `AI.save`/
`AI.load` checkpoints), real HTTPS and file downloads, web server
(HTML/CSS/JS + JSON API), GUI windows (`std/gui.vel`, Sail Focus
app), standalone `vela build` apps, SQLite, tasks/channels/event
loop, cycle collector, exact bigint (`123n`) and decimal money
(`12.30d`) that work everywhere a number works, safe linear-time
regex, tail calls, formatter/profiler/LSP/debugger, package fetch
with local registry version solving, and deep adversarial fixes
(segfaults, hangs, silent wrong answers). Gate at release: audit
217/217, 97/97 numbered examples, std_all 116 checks over 61
modules, 895 scenario checks, malformed fuzz clean. Honest limits:
GPU execution unverified, native Windows build not yet (WSL),
tensors float64-only, no hosted package registry.

Deep session (2026-12-23 evening): exact numbers are real numbers.

### Fixed

- **Silent wrong answers**: `repeat 2n times` / `repeat 2d times`
  ran zero times, and a match pattern `2n =>` matched `0` —
  suffixed literal tokens carry `num == 0` and two parser paths
  read it. Both now build the real literal value.
- **Empty set truthiness**: `#{}` was truthy while `[]`, `%{}`,
  `""` and `0` are falsy (the set's internal marker counted as a
  member). Empty sets are falsy now.
- **`contains(range, x)`** threw while `x in range` worked; ranges
  and tensors now answer `contains` exactly like `in`.

### Added

- **Exact numbers everywhere a number works**: `abs`/`floor`/
  `ceil`/`round`/`sign`/`min`/`max`/`pow`/`gcd`/`lcm` keep the
  exact kind (`abs(-1.5d)` is `1.5d`, `gcd(12n, 18n)` is `6n`);
  approximate math (`sqrt`/`sin`/`log`/...) accepts bigint/decimal
  and converts; indexes, slices, ranges, repeat counts, tensor
  shapes/elements, `substr`/`chunks`/`windows`, timers and
  `decimal_round` places accept exact kinds. `2d ** -2` is exactly
  `0.25`. Example 101; audit suite 217 checks in 32 sections;
  97/97 numbered examples.


Round 4 (2026-12-23): debugger, exact decimal money, event loop,
registry solving, token-aware formatter.

### Added

- **Debugger**: `vela debug program.vel --break N` — step/next/
  continue/locals/print/stack/quit, main file.
- **Exact decimal**: `12.30d` literals, `decimal("19.99")`,
  `decimal_round(x, places)` half-even, exact + - * / % ** and
  comparisons, sum/sorted/JSON aware. Example 100.
- **Event loop**: `after`/`every`/`cancel_timer`/`run_loop`/
  `loop_stop` timer async (cooperative, no races).
- **Local registry**: `VELA_REGISTRY` index.txt, `vela pkg search`,
  `vela pkg add name@^1.0.0` with constraint solving over the
  dependency closure. No central registry is faked.
- **Formatter**: token-aware spacing around operators/commas
  (strings/comments untouched), still idempotent.


Sail Focus (2026-12-23): a beautiful window app, and the styling
words it needed.

### Added

- **Sail Focus** (`projects/sail-focus/`): a pink-scrapbook focus
  timer in 100% Vela — canvas-drawn sail that crosses as time runs
  down, tasks remembered via `std/store.vel`, slider/checkbox/entry.
- **GUI styling**: every widget answers `style(%{bg, fg, font_family,
  font_size, font_weight, relief, border, padx, pady, ...})`
  (`gui_style` native, whitelist words only); `win.frame(...)` rows
  with side-by-side widgets; canvas `words` with colour/size/anchor/
  font, `shape` polygons, line widths and outlines.

Keep-working round 3 (2026-12-23): real apps, exact numbers, no leaks.

### Added

- **Websites**: `std/web.vel` — `Web.site()`, `page`/`answer` routes
  with `:name` pieces, `files` static serving with content types and
  traversal guard, `json`/`reply`/`redirect`, `fill` templates with
  escaping, query/form/JSON bodies, page reading (`title`/`links`/
  `text_of`). Runnable site in `projects/web-demo/`.
- **Window apps**: `std/gui.vel` — `Gui.window`, label/button/entry/
  checkbox/slider/canvas in Vela words over Tk (dlopen, honest error
  without display/Tk). Verified headlessly under Xvfb; runnable app
  in `projects/counter-app/`.
- **Standalone apps**: `vela build app.vel --name MyApp [--icon
  icon.png]` bundles interpreter + program + imports into one
  executable that runs from any folder without a Vela install.
  Linux icon + `.desktop` written; Windows `.exe` needs a Windows
  build (mingw/WSL notes in README) — never faked.
- **Terminal apps**: `std/term.vel` — paint/bold/bar/spin/table/
  ask/confirm/choose/key/size; colour off when piped or `NO_COLOR`.
  Runnable CLI in `projects/notes-cli/`.
- **Downloading**: `Http.download(url, path, %{sha256, progress,
  resume})` streams in 256 KB pieces, follows redirects, verifies
  the fingerprint. **HTTPS** now verifies real certificates via
  dlopen OpenSSL (proxy CONNECT honoured).
- **Packages fetch from outside**: `vela pkg add <git-url|archive-url>`
  into `packages/` with `vela.lock`; `list`/`update`/`remove`.
  No central registry yet — you give the address.
- **Exact big integers**: `123n` literals, `bigint(x)`, exact
  arithmetic/comparison/bitwise/shifts, JSON big ids round-trip,
  SQLite big integers exact, `sum`/`sorted`/sets agree with `==`.
- **Cycle collector**: discarded closure/object cycles are reclaimed
  (50k discarded counters: 58.6 MB → 11.0 MB peak RSS);
  `gc_collect()` / `gc_stats()`.
- **`...rest` parameters and `f(...xs)` spread calls.**
- **Editor support**: `vela lsp` — diagnostics with plain hints,
  completion (keywords/builtins/file names/`Alias.` members),
  document symbols, formatting, hover.
- Examples 98–99; `audit-tests/scenarios_round3.vel` (49 checks);
  61 std modules, 639 public functions, 95 examples.

### Fixed

- Top-level and module `defer` now run; builtin named arguments
  throw instead of being ignored; slice assignment with a step
  writes exactly the selected slots; set destructuring explains
  itself; record redeclaration keeps trait impls and `type()` of
  old instances; `zeros` huge-shape wording; `Task.spawn` nil
  arguments; SQLite parameters bind across statements (too few/many
  throw) and big integers round-trip exactly.

Keep-working round (2026-12-23): remaining feasible gaps attacked.

### Added

- **Formatter**: `vela fmt file.vel [--check]` — reindents by block
  depth, never rewrites tokens/strings/comments, idempotent, refuses
  to format a program that does not parse.
- **Profiler**: `vela --profile file.vel`, plus `profile_start()` /
  `profile_stop()` returning per-function calls and seconds.
- **Cooperative tasks + channels**: `spawn_task`, `yield_task`,
  `run_tasks`, `task_result`, bounded `channel`/`chan_send`/`chan_recv`
  (one task runs at a time — no data races by construction;
  deadlock is a named error), wrapped by `std/task.vel`.
- **SQLite**: `sqlite_open`/`sqlite_exec`/`sqlite_close` via dlopen of
  the system libsqlite3 (honest error when absent), `?` parameters,
  rows as maps; wrapped by `std/sqlite.vel`.
- **Packages**: `vela pkg init|add|list` with a `vela.toml` manifest;
  imports resolve local dependencies and `packages/`.
- **12 new std modules** (58 total, 608 public functions): `rng`
  (seeded), `heap`, `deque`, `graph`, `complex`, `fraction`, `ini`,
  `semver`, `compress` (pure-Vela LZ77+Huffman), `store` (embedded
  JSON document store), `task`, `sqlite`.
- **Tail calls** now flow through match arms, ternary branches, `??`
  and pipes. **Live import bindings**: selective/bare imports and
  namespace maps see module variables changed after import.
- **Forged shapes rejected**: records, enum payloads and sets carry
  unguessable construction tokens — `%{"__record": "Point"}` is a
  plain map, not a Point; internal markers no longer leak through
  `keys`/`values`/`len`/`has`/JSON/print.
- `s <- s + text` appends in place like `s += text`.
- Example 97; `audit-tests/scenarios_keep.vel` (28 checks);
  std_all 111 checks across 58 modules; 93/93 examples pass.

Grand sweep (2026-12-23): Vela compared against Python/Rust/Go/JS/
Lua/Ruby/Elixir/Zig/Kotlin/Swift; gaps filled, holes closed.

### Added

- **Tail calls**: `-> f(args);` as a function's last act reuses the
  frame — tail recursion (including mutual) runs in constant stack.
  Defers run per frame; `try` still catches.
- **Safe regex**: replaced backtracking `std::regex` (a 30-char evil
  pattern hung for minutes) with a linear-time Thompson NFA/Pike VM.
  Capture groups now exposed: `re_find`, `re_groups`, `re_split`;
  `re_replace` supports `$1`..`$9`. Backreferences/lookaround throw
  a clear error instead of hanging.
- **New builtins**: `chr`/`ord`, `base64_decode`, `sha256`,
  `hmac_sha256`, `pbkdf2_sha256`, `random_bytes`, `uuid`,
  `run_argv` (subprocess without a shell, split stdout/stderr,
  stdin, timeout), `http_request` (plain HTTP; https errors
  honestly), `fs_stat`, `make_dir`, `rename_file`, `copy_file`,
  `utc_offset_min`, `is_terminal`.
- **CLI**: `vela check file.vel` (parse only), `vela test [dir]`
  (discovers `*_test.vel`/`test_*.vel`), `vela -e "code"`,
  `vela -` (stdin), shebang lines ignored.
- **11 new std modules** (46 total, 471 public functions):
  `csv`, `date`, `hash`, `url`, `log`, `cli`, `test`, `stream`
  (lazy sequences), `fs`, `regex`, `http`. `std/encode` gained
  base64 + HTML escape; `std/check` gained `assert_throws`,
  `assert_contains`, `assert_not_eq`.
- **AI leftovers**: conv2d stride/padding/dilation with a real
  backward (gradients now flow to the input — previously only
  weight/bias, so stacked convs silently stopped learning below
  the top layer), `lstm_layer`, int8 `export_quantized` /
  `load_quantized`.
- **Crash fixes from adversarial probing** (~180 programs):
  callback-routed recursion (`map`/`reduce`/`group_by`) segfaulted
  near the depth limit — natives now charge extra stack depth;
  `set_max_depth` clamps to the stack-safe 2000 and rejects nan/inf;
  20,000-term operator chains are a clean parse error. Also:
  `new Namespace.Record{...}` works, JSON floats round-trip exactly
  (17 digits) and invalid UTF-8 becomes U+FFFD, defer failures are
  named during `throw` unwinding, short destructure rows in
  `repeat` throw, huge range spreads error instead of OOM, and
  `#{nan} == #{nan}` agrees with set membership.
- Examples 94–96; `audit-tests/scenarios_grand.vel` (77 checks);
  std_all 99 checks across 46 modules; 92/92 examples pass.

Story AI (2026-12-23): `projects/story-ai/` — a tiny GPT story
chatbot in pure Vela, trained on a 250-story TinyStories subset
(CDLA-Sharing-1.0, Eldan & Li). Building it found and fixed two
real holes: tiny_gpt attention had **no causal mask** (the model
cheated by reading future words; loss looked great, generation was
garbage — now causal, regression-checked), and autograd training
**leaked ~8 MB/step** (named nested backward closures form
reference cycles; now inline lambdas + graph freeing, OOM near
step 950 → stable). scenarios_ai 136 checks.

Vela AI round 2 (2026-12-23): own data, saved brains, and every
hole a PyTorch/NumPy comparison audit found, closed.

### Added

- **Checkpoints**: `AI.save`/`AI.load` `.vela-model` readable JSON
  (architecture, bit-exact weights, metadata, optimizer state,
  checksum), `load_weights`, `load_optimizer`, `checkpoint_info`,
  `state_of`/`load_state`. Corrupt/edited/wrong-shape files throw
  named errors; loaded predictions are identical.
- **Own data**: `load_csv`/`parse_csv` (quoted fields, CRLF, BOM,
  categorical one-hot, median imputation, label/feature selection),
  `load_json`/`load_jsonl`, `dataset_from_records/lists/function`,
  `load_text`/`text_dataset`/`generate_text`/`bag_of_words`,
  `load_pgm`/`load_ppm`, standardizer without leakage,
  `transform_records`/`transform_csv` reusing the training encoding.
- **Layers**: dropout, batch_norm, layer_norm, embedding, conv2d,
  max_pool2d, flatten, multi-head attention, transformer_block,
  tiny_gpt (+ `generate_gpt` sampling), rnn/gru, custom layers,
  train/eval mode, `predict_model`.
- **Training ecosystem**: detach/without_grad/freeze, grad
  clipping, LR schedulers (warmup/cosine/step/linear), weight
  decay, early stopping, stratified split, data_loader,
  augmentation, BCE/Huber/MAE losses, label smoothing/class
  weights/ignore, precision/recall/F1/AUC/R² metrics, `summary`.
- **Silent-wrong-training fixes** from the audit: optimizer `lr`
  is live (schedulers/resume previously did nothing), constants
  receive no gradient, second `backward` throws, variables copy
  their tensor (no aliasing), shared-layer params deduplicated,
  nested sequential checkpoints, nan/inf guards with named errors,
  mse shape check, input validation widening.
- Examples 86–93 (CSV train+save, load+predict, text generation,
  simulation controller, data formats, CNN, tiny GPT, training
  tools) with `examples/data/`; scenarios_ai 64 → 135 checks;
  std_all 88 checks; standard library 35 modules / 371 public
  functions (`std/ai.vel` 166).

Vela AI (2026-12-23): tensors, autograd, and neural-net training in
Vela's own syntax — PyTorch-shaped, honestly scoped.

### Added

- Native **tensor** value: shape + contiguous doubles + device,
  broadcasting arithmetic, `@` matmul (incl. batched), reductions,
  reshape/transpose/squeeze/unsqueeze/concat, indexing/slicing/row
  assignment/iteration/spread, `set_seed`/`rand_tensor`/`randn`,
  `relu`/`sigmoid`/`tanh`/stable `softmax`, shape/device errors
  showing both shapes and how to fix the call. 38 new builtins
  (177 total).
- `std/ai.vel` (52 functions): reverse-mode autograd, linear/
  sequential/MLP layers, activations, MSE/cross-entropy, SGD with
  momentum and Adam, finite-difference `gradcheck`, blobs/moons/
  circles datasets, train/test split, mini-batches, predict/
  accuracy/confusion, training-loop helper.
- `std/tensor.vel` (14 functions): describe, normalize, standardize,
  diag/trace, cosine, distance, one_hot, all_close, …
- Examples 81–85 (tensors, XOR, moons, regression, digits — all
  train to measured accuracy), `audit-tests/scenarios_ai.vel`
  (64 checks), tensor/training benchmarks, TUTORIAL Part N,
  SPEC §13.10. Standard library is now 35 modules / 257 public
  functions; audit suite 203 checks in 31 sections.
- **GPU device**: OpenCL backend loaded dynamically (broadcast,
  unary, matmul, transpose, axis-sum kernels; FP64 or FP32 by
  device) behind `tensor(..., "gpu")` / `AI.mlp(..., "gpu")`, with
  honest `gpu_available()`/`gpu_info()`. Implemented but
  **unverified on GPU hardware** — no GPU on the dev machine;
  requesting `"gpu"` without a driver errors cleanly, never a
  silent CPU pretend.

### Fixed

- Module-private names leaked: `_`-prefixed helpers (e.g.
  `rand._trunc0`, all of `std/ai.vel`'s internals) were exported by
  namespace/selective/bare imports. Names starting with `_` are now
  private to their module, as documented.
- `concat(tensor, tensor)` silently returned a list of two tensors;
  it now throws with guidance toward `concat([a, b], axis)`.
- Spread `[...t]` rejected tensors; it now spreads rows like
  iteration. `std/json` `stringify_pretty` crashed on tensors
  (mistook them for records); tensors now render as nested arrays.


## Earlier unreleased (2026-12-22)

Deep session 2026-12-22: import search path, committed benchmarks, and
a crash/hang/silent-wrong-answer sweep (audit suite now 195 checks in
30 sections).

### Added

- Import resolution now falls back to each `VELA_PATH` folder and then
  to the folder containing the `vela` executable, so
  `import "std/math.vel"` works from any project folder while `std/`
  sits beside the binary. Missing-module errors list every place
  searched and explain the rule.
- `benchmarks/` — five fixed programs (fib, loop, maps, sort, string
  building) with a runner and dated measurements, so performance
  claims are reproducible.

### Fixed

- Segfaults: `union`/`intersect`/`difference` (and `set_*` aliases) on
  non-set arguments; `sorted` with an inconsistent compare function
  (now a merge sort, stable and crash-proof).
- Hang: range iteration at huge magnitudes (`1e18 through 1e18`) and
  float ranges emitting the exclusive endpoint — iteration is now
  count-based, so spread/`repeat`/`len` agree.
- `defer` errors were silently swallowed on `->`/`bail`/`skip`; every
  defer now runs and its error propagates.
- Match patterns with a typo'd enum/variant silently fell to the
  catch-all; they now error naming the real variants. Enum
  constructor named arguments bound positionally (reordering swapped
  fields); they now bind by name and validate.
- A declaration could silently overwrite a `:=` variable in the same
  scope; it now errors (redeclaration of the same kind still
  replaces). Old record instances now fail `is` after redeclaration.
- Sets merged distinct numbers that print alike
  (`1.000000000000010` vs `...011`); membership keys are now exact.
- `gcd(1e20, 1e20)` was negative, `gcd(nan, 2)` answered 2, `lcm`
  overflowed; all fixed. `sign(nan)` is `nan`, not 0.
- Slice bounds cast inf/huge values to garbage (`[1,2,3][0:1e20]` was
  `[]`); huge bounds clamp, nan/inf throw. `chunks` accepted
  negative/nan sizes. Subnormal numbers (`1e-320`, `5e-324`) were
  rejected as out of range in literals, `num()`, and JSON.
- Selective import could take `__`-private names; module load errors
  now name the module and line and are catchable; module-function
  errors name the module file/line; importing the main program back
  is circular instead of re-executing it; deep import chains no
  longer leak file descriptors; `p is T.Point` / `x is T.Shape`
  through a namespace now answer correctly. Importing a directory
  silently succeeded; it now errors.
- `text += piece` in a loop copied the whole string every append
  (quadratic); it now appends in place — string-building benchmark
  1.88 s → 0.17 s, with value semantics for other names preserved.


Standard-library lock-in: every `std/` module was rewritten against a
shared contract — bad input throws a message naming the function,
what it got, and how to fix the call; nothing silently guesses. Each
module header now documents arguments, returns, throws, and mutation.
191 public functions across the 33 modules (plus 6 internal
`_`-prefixed helpers that module exports make reachable but that are
not public API). SPEC §14, TUTORIAL Part E, and the README table now
list the full surface.

### Added

- `encode.from_hex` (validated inverse of `to_hex`: odd length,
  non-hex digits, and invalid UTF-8 throw with the position named)
  and `json.stringify_pretty` (indented JSON for files humans read).
- `list.head_or` / `list.last_or`, `find.find_first_or` — fallback
  forms for when `nil` is a real item and `head`/`last`/`find_first`
  answering `nil` would be ambiguous.
- `set.from_list` / `set.to_list`; `sort.by_key` / `sort.by_key_desc`
  for sorting maps/records/pairs by a key function.
- `math.round_to` (halves away from zero), `stats.median`,
  `stats.variance` (population, divide by n), `stats.stdev`,
  `rand.chance`, `rand.shuffle` (new array, input unchanged),
  `logic.none_true`, `check.assert_false`, `check.assert_near`,
  `result.unwrap`, `result.and_then`, `counter.most_common`,
  `memo.size`.
- Scenario test suites in `audit-tests/`: `scenarios_core.vel`
  (7 real programs, 46 checks), `scenarios_text.vel` (131 checks),
  `scenarios_collections.vel` (194), `scenarios_math.vel` (113), and
  `scenarios_system.vel` (81) — whole small programs with exact
  expected outputs, proving features work combined. The audit suite
  is now 166 checks in 28 sections, and `std_all.vel` is 80 behaviour
  checks over all 33 modules (it used to only import each module and
  count its exports). Run commands are in the README Tests section.

### Fixed

- **`time.now_sec` returns true seconds.** It used to return
  milliseconds by passing the built-in `now()` through unchanged, so
  the name lied by a factor of 1000. The built-in `now()` is
  unchanged and still milliseconds; code that treated `now_sec()` as
  milliseconds must switch to `now()`.
- `art.checker` drew a whole extra row and column off-canvas
  (off-by-one); it now draws exactly the squares that cover the
  canvas, and `cell` 0 throws instead of looping forever.
- `io.read` on a directory throws instead of silently returning `""`
  like an empty file. `path.join2`/`dirname` collapse repeated
  slashes (`join2("a//", "/b")` is `"a/b"`).
- Padding is exact-width everywhere (`text.pad_left`/`pad_right`,
  `str.pad`/`pad_end`, `fmt.num_pad`): a multi-character fill repeats
  as a pattern cut to the missing width (`pad_left("7", 5, "ab")` is
  `"abab7"`, never an overshoot), and an empty/`nil` fill or a
  negative/fractional width throws. `fmt.num_pad` is sign-aware:
  `num_pad(-7, 5)` is `"-0007"`, not `"000-7"`.
- `text.lines` strips the `\r` of CRLF endings; `text.title_case`
  starts a word after a hyphen too (`"mary-jane"` → `"Mary-Jane"`);
  `fmt.repeat_str` throws on negative/fractional counts instead of
  returning `""` or rounding up.
- `convert.to_bool` understands only recognized words
  (`"true"/"1"/"yes"/"on"`, `"false"/"0"/"no"/"off"/""`) and throws
  on anything else — `"false"` and `"0"` used to be true.
  `convert.to_num(true)` is `1` (was `nil`); `convert.to_int` answers
  `nil` for inf/nan (was `nan`, which poisoned later maths).
  `json`/`encode` validation failures throw messages naming the
  function.
- `chunk.of`/`slide`, `range.ints_by` step 0, and negative/fractional
  `list.take`/`drop` counts throw instead of quietly giving `[]` or
  a wrong-length list. `bag` keys are typed — `1` and `"1"` are
  different items, and `to_list` returns the original kind.
  `map.invert` throws on duplicate values (including `1` vs `"1"`)
  instead of silently dropping an entry. `sort.desc`/`by_key_desc`
  are stable: ties keep their original order instead of flipping.
- `math.clamp`/`in_range` throw on reversed bounds, `math.even`/`odd`
  throw on fractional numbers, and `rand.int_between` throws on
  reversed or fractional bounds — no silent swapping or fractional
  "integers". `result` readers validate the shape, so a forged or
  half-built result throws instead of being read as ok/err.
  `table`/`queue`/`stack`/`env` validate their inputs and throw
  named errors instead of treating strings as rows/items or letting
  the OS silently refuse a bad variable name.
- Mutation contracts are now stated in every header: most functions
  return new values; `bag.add`, `counter.inc`, `map.put`,
  `memo.set`/`get_or`, `queue.enqueue`, `set.add`/`remove`, and
  `stack.push_s`/`pop_s` mutate and return the same value, while
  `queue.take_front` returns `[value, new_queue]` without mutating.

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
