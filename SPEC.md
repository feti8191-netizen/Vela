# Vela Language Specification (working draft)

Vela is an **interpreted** language. This document states intended runtime behavior.  
Where implementation and this SPEC disagree, that is a bug in one of them.

## 1. Source and evaluation

- Programs are UTF-8 text evaluated top to bottom.
- Evaluation is eager.
- Types are dynamic; optional annotations are checked at runtime when present.

## 2. Values

Nil, number, string, bool, array, map, set, range, function, native, record instance, enum variant.

## 3. Bindings

| Form | Meaning |
|------|---------|
| `x := e` | Bind `x` immutably. Error if `x` already bound in this scope. |
| `x <- e` | Assign to mutable `x`, or create mutable `x`. Error if `x` is immutable. |

## 4. Functions

- `name(params) ==> body` declares a function.
- `-> e` returns from the innermost function.
- Defaults: trailing `param := expr`, evaluated at call time when omitted.
- Pipe: `x |> f` means `f(x)`; `x |> f(y)` means `f(x, y)`.

## 5. Control

- `when` / `else when` / `else` — condition required before `{`
- `unless`, `until`, `loop`
- Loop exit: `bail` or `stop`; continue: `skip` or `next` (error outside a loop)
- `repeat i from A to B [by S]`, `through` for inclusive end
- `repeat x in collection`
- `repeat N times { ... }`

## 5b. Readable aliases

| Word form | Symbol form |
|-----------|-------------|
| `and` / `or` / `not` | `&&` / `\|\|` / `!` |
| `stop` / `next` | `bail` / `skip` |
| `ask` / `say` | `readline` / `print` |

## 5c. `is` and `in`

- `e is Type` — type or tag checks  
- `e is empty` / `e is not empty`  
- `x in collection` — membership  

## 6. Errors

- `throw e` raises; `try` / `catch` handle.
- `try_num` returns `nil` on failure; `num` throws.
- Division or modulo by zero throws.

## 7. Modules

- `import "path"` / `import "path" as name` / selective import when supported  
- Paths resolve relative to the importing file; modules are cached.

## 8. Quality

- Smoke tests: programs under `examples/`
- Interpreter entry: `./vela` and `./vela file.vel`

## 9. Audit clarifications (2026-12-15)

- Strings are UTF-8 text: `len`, indexing, slices, `chars`, `substr`,
  `reverse`, and `repeat c in s` count characters, not bytes.
- Record construction checks declared fields: missing, unknown, duplicate,
  or wrongly-typed fields are runtime errors. Assigning a declared record
  field checks its type. Accessing an undeclared enum variant is an error.
- A value that contains itself prints with `[...]` / `%{...}` instead of
  crashing; `json_stringify` on a cycle throws.
- Circular imports are a runtime error. Modules are cached by resolved path.
- `repeat n times` accepts a whole-number variable as well as a literal.
- CLI: `./vela file.vel a b` and `./vela file.vel -- a b` pass `a`, `b` to
  `args()`. REPL expressions may omit the trailing `;`.
- `sorted(xs, cmp)`, `range(end)`, `range(start, end, step)`,
  `reverse(string)`, and `index_of(array, value)` are supported.
- Runtime errors inside functions print a bounded call stack.

## 10. Audit clarifications (2026-12-17)

- Set membership and `unique` are typed: `1` and `"1"` (likewise `nil` /
  `"nil"`, `true` / `"true"`) are different members.
- A function that repeats a parameter name is an error when called,
  instead of the later parameter silently shadowing the earlier one.
- `repeat (expr) times { ... }` takes its count from any expression
  (example: `repeat (len(items)) times { ... }`), read once; the count
  must be a whole number, like the literal and variable forms.
- Code nested extremely deeply (thousands of parentheses, brackets, or
  blocks) is a clean parse error, never a crash.

## std/map helpers (2026-12-20)

- `merge(a, b)` — new map, `b` wins on shared keys, inputs unchanged.
- `map_values(m, f)` — new map, `f` applied to every value.
- `pick(m, wanted)` / `omit(m, unwanted)` — new map with only / without keys.
- `invert(m)` — keys and values swapped; values become text keys via `str()`.

## Error reporting (2026-12-20)

Parse errors show line, source line, caret, and a syntax hint. Runtime errors
show line, source line, caret, and the specific cause (including operand
types for operator errors) — no generic syntax hint.

## 11. No silent wrong answers (2026-12-20)

- String escapes: `\n \t \r \b \f \\ \" \0` and `\uXXXX` (surrogate pairs
  allowed). Any other escape (e.g. `\d` — write `"\\d"` for regex) is a
  parse error, never a silently dropped backslash.
- Records, enum payloads and sets have a fixed shape: reading or writing a
  field they do not have is a runtime error listing the real fields.
  `value?.field` still gives `nil`, and a plain map still gives `nil` for a
  missing key. Record/enum fields use dot access; `p["x"]` is an error, so
  index assignment cannot bypass record field/type checks. Enum values and
  sets cannot gain fields; change a set with `set_add`/`set_remove`.
- `x is Type`: `Type` must be a built-in (`num str bool arr/array map set
  range fn/function nil any empty`) or a declared record/enum/trait name.
  An unknown name is a runtime error, not silently `false`. A dotted string
  only matches `is EnumName` when that enum is declared and has that variant.
- Bitwise `& | ^ << >> ~` need whole numbers in 64-bit range; fractions,
  `nan`/`inf` and overflowing shifts are runtime errors, never truncation.
- `sorted` cannot order `nan`, and a compare function returning `nan`
  is a runtime error.
- `json_stringify`: a set encodes as a JSON array of its members, a record
  as an object of its fields (methods skipped), plain map keys are kept
  as-is. Functions, ranges, enum values, `nan` and `inf` have no JSON form
  and throw instead of silently becoming `null`. `json_parse` rejects
  invalid escapes and lone surrogates.
- Error hints name the actual problem (operand kinds for operator errors)
  and cover indexing, `in`, fields, `is`, JSON, bitwise, sorted compare,
  enum arity, duplicate parameters, unknown record/trait, slices and asserts.

## 12. Deep values, match honesty, assert form (2026-12-21)

- Printing and `==`/`!=` walk values without a depth limit: a value
  nested 100000 deep prints and compares correctly (printing used to
  crash; equality used to answer `false` past 200 levels). Two
  separately built cyclic values with the same shape are equal.
  A native function equals itself (`print == print`).
- `assert(cond, "msg");` and `assert cond, "msg";` both work and fail
  when `cond` is false. `assert (x) == 6;` is a grouped condition.
- Match patterns tell the truth: a map pattern key that is absent does
  not match (a present `nil` does); an enum pattern must name exactly
  the payload count; a name bound twice in one pattern must match the
  same value both times (`[a, a]` matches `[1, 1]`, not `[1, 2]`).
  A guard that cannot compare its value (e.g. `n < 0` when `n` is a
  list) skips the arm; a guard mistake such as an undefined name is a
  runtime error, not a silent skip.
- Spreading a range respects its step and direction:
  `[...(0 to 10 by 2)]` is `[0, 2, 4, 6, 8]`,
  `[...(5 through 1 by -1)]` is `[5, 4, 3, 2, 1]`.
- `upper`/`lower` (and `to_upper`/`to_lower`) map Latin-1, Greek and
  Cyrillic letters as well as ASCII. Characters whose case change is
  not one-to-one (`ß`, `İ`) are left unchanged.
- std/text `repeat_text(s, n)`: `n` must be a whole number; the text
  is built by doubling, so large repeats stay fast.
