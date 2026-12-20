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
