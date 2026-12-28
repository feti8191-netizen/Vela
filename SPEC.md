# Vela Language Specification

Vela is an **interpreted**, dynamically typed language with its own syntax.
This document is the topical reference for the language as implemented by
`vela.cpp` + `src/*.hpp` section modules (version `Vela 1.10.0`): lexical structure, values, bindings,
operators, control flow, functions, collections, records/enums/traits/match,
modules, errors, drawing, tensors and AI, the command line and REPL,
the 262 built-in functions (plus the PI/E/TAU/INF constants), the
86-module standard library (848 public functions), and known
limits.

Where implementation and this SPEC disagree, that is a bug in one of them.
Where current behaviour is known to be broken or surprising, this SPEC says
so explicitly (marked **Known limit**) instead of describing the intended
behaviour as if it already worked. §15 collects those limits in one table.

Conventions: `e` is an expression, `x` a name, `T` a type name. "Throws"
means a runtime error (catchable with `try`/`catch`, §10). Examples are in
exact Vela syntax; a trailing comment shows the printed result where useful.

## 1. Source and lexical structure

### 1.1 Source text

- Programs are UTF-8 text, evaluated eagerly, top to bottom. There is no
  compile step for running a program (`vela build` packages a standalone
  app around the interpreter; it does not compile to native code).
  Invalid UTF-8 anywhere in the source
  — string literals and comments included — is a syntax error naming
  the line and byte; write a raw byte value as `bytes"\xff"`, never as
  the byte itself inside a string.
- Newlines are not significant (except inside comments and string literals).
- A UTF-8 byte-order mark at the start of a file is accepted and skipped.

### 1.2 Comments

```vela
// line comment, to end of line
/* block comment; block comments do not nest */
```

An unterminated block comment is a parse error.

### 1.3 Identifiers and keywords

Identifiers are ASCII only: `[A-Za-z_][A-Za-z0-9_]*`. A name such as
`café` is a parse error ("unexpected character 'é'"), even though strings
are UTF-8 (§2.3).

The 38 keywords are reserved and cannot name variables, parameters, or
fields:

```
when else loop repeat from to through in bail stop skip next and or not
assert is throw try catch record new match import as enum trait impl for
defer by until unless draw true false nil
```

Not keywords (contextual identifiers, usable as ordinary names): `times`,
`self`, `empty`, the type names (`num`, `str`, …), the contract/test
words `needs`, `promises`, `always`, `check`, `failed`, `done`, `answer`,
the effects words `touches`, `files`, `net`, `nothing` (§6.6),
the flow words `flow`, `give` (§6.7), and `must` (§6.8) —
each means something special only in the one place it is expected
(§5.2, §5.4, §6.6, §8.1), so `needs := 1;`, a parameter named `answer`,
a record field named `always`, and a variable named `must` all keep
working. Note `for` is
reserved but is **not** a loop; it appears only in `impl T for P` (§8.4),
so `for i in xs { }` is a parse error. Using a reserved word as a
name is a parse error that says so and suggests a rename —
`from := 1;` reports "'from' is a reserved word in Vela and cannot
be used as a name — rename it, e.g. 'from_value'". A map key may
still spell one as text: `%{"from": 1}` read with `m["from"]`.

Built-in names (`print`, `len`, `log`, `exp`, `INF`, `rgb`, …) are
pre-bound and fixed, but they are not reserved: `log := [];` shadows
one fixed in the current scope and a parameter named `log` is an
ordinary changeable parameter, and inside a function
`log <- [];` creates a changeable local that shadows it. Only at
top level does `log <- [];` fail: that is a runtime error naming
it as a built-in name and listing the rename / `:=` shadow /
parameter options.

### 1.4 Number literals

Decimal integers and floats with optional exponent: `42`, `3.14`, `1e3`,
`1.5e-2`. Leading zeros are allowed (`007` is 7). Hex and binary literals
are `0xFF` and `0b1010`, and `_` may separate digits in any of these
(`1_000_000`, `0xFF_FF`); the `n` suffix makes a bigint (`0x10n`).
There is no `.5` and no trailing-dot `5.`. A literal outside double
range (`1e999`) is a parse error.

### 1.5 String literals and interpolation

- Double quotes only; there are no single-quote strings.
- A string literal **may span multiple lines literally**; the newlines are
  part of the string.
- Escapes: `\n \t \r \b \f \\ \" \0` and `\uXXXX` (surrogate pairs allowed,
  so `"\uD83D\uDE00"` is one character). Any other escape is a parse error,
  never a silently dropped backslash: write `"\\d"` for a regex `\d`.
- Interpolation: `"${expr}"` inserts `str(expr)`. The interpolated
  expression may contain string literals, even nested interpolation
  (`"${"x ${name} y"}"`). An empty `${ }` is a parse error naming the
  string's line. A bare `$x` or `$$` is literal text.

```vela
name := "Ada";
print("hello ${name}, len ${len(name)}");   // hello Ada, len 3
```

- Format spec: `"${expr:spec}"` formats the value instead of plain
  `str(expr)`. The spec grammar is `[fill][align][width][,][.precision][type]`:
  align `<` left, `>` right, `^` centre (default: numbers right, text
  left); width is a minimum width in **characters** (a leading `0`, as in
  `06`, zero-pads numbers after the sign); `,` groups thousands; `.N` is
  decimal places for `f`/`%` (or a truncation length for text); type is
  `f` (fixed), `%` (percent: ×100 plus `%`), or `hex`/`HEX`/`bin`/`oct`
  for whole numbers. A bad spec is a parse error naming the examples.

```vela
total := 1234.5d;
share := 0.125d;
print("${total:,.2f}");    // 1,234.50
print("${share:.1%}");     // 12.5%
print("${1234567n:,}");    // 1,234,567
print("[${"red":<12}]");   // [red         ]
print("${255n:hex}");      // ff
```

  `decimal` and `bigint` formatting is **exact** — it never detours
  through a plain number, so `${12345678901234567890n:.2f}` keeps every
  digit and decimal rounding is half-even like `decimal_round`
  (`${2.675d:.2f}` is `2.68`, `${2.665d:.2f}` is `2.66`). A plain number
  formats as the double it is. `f`/`%`/`,` need a number and
  `hex`/`bin`/`oct` need a whole number; anything else throws. The
  spec colon is told apart from ternary/slice/map colons, so
  `"${cond ? "yes" : "no":<5}"` and `"${xs[1:2]}"` both work.

### 1.6 Statement terminators

`;` is required after bindings, expression statements, `->`, `throw`,
`assert`, imports, `bail`/`stop`, `skip`/`next`, and expression-bodied
function declarations. It is not required after blocks or after
`when`/`loop`/`repeat`/`try` bodies, record/enum/trait/impl declarations,
or block-bodied function declarations. Extra `;` are ignored. In the REPL
the trailing `;` may be omitted (§12.2).

## 2. Values and types

### 2.1 Value kinds

| Kind | `type(x)` | Literal / construction |
|------|-----------|------------------------|
| nil | `nil` | `nil` |
| number | `num` | `42`, `3.14` |
| string | `str` | `"text"` |
| bytes | `bytes` | `bytes"hi"`, `bytes([104, 105])` (§2.3) |
| bool | `bool` | `true`, `false` |
| array | `arr` | `[1, 2, 3]`, tuples (§3.4) |
| map | `map` | `%{name: "Ada"}` |
| set | `set` | `#{1, 2, 3}`, `set(...)` |
| range | `range` | `1 to 5`, `1 through 5 by 2`, `range(...)` |
| function | `fn` | user functions, lambdas, and native built-ins |
| flow | `flow` | calling a `flow` declaration (§6.7); a lazy, single-use sequence |
| record instance | the record name, e.g. `Point` | `new Point{x: 3, y: 4}` |
| enum value | `"Enum.Variant"` for payload variants | `Shape.Circle(2)`; unit variants are plain strings (§8.3) |

Types are dynamic. Optional annotations (§3.3) are checked at runtime.
Arrays, maps, sets, and records are **shared references**: `b := a;
push(b, 3);` also changes what `a` sees.

### 2.2 Numbers

Numbers are IEEE-754 doubles; there is no separate integer type, but
exact kinds sit beside them. A plain double holds integers exactly
only up to 2^53, so an integer literal past 2^53 is an exact
`bigint` by itself: `9007199254740993` means itself (type `bigint`,
`9007199254740993 + 1` is `9007199254740994`), never the rounded
double `9007199254740992` — the same rule JSON parsing uses for big
ids. The `n` suffix forces bigint at any size (`123n`, `0xFFn`); a
decimal point or exponent still means a plain double
(`9007199254740993.0`, `9e15`). Printing uses 15 significant digits:
`0.1 + 0.2` prints `0.3`, whole numbers print without `.0` below
1e15 and in exponent form at or above it (`1e15` prints `1e+15`),
and `-0` prints `0`.

`nan`, `inf`, and `-inf` exist (from `sqrt(-1)`, `INF`, `log(0)`), but
division and modulo by zero throw, so `1 / 0` never yields `inf`.

Exact kinds divide honestly. `bigint / bigint` is the exact whole
quotient truncated toward zero (`10n / 4n` is `2n`, `-7n / 2n` is
`-3n`) and `bigint % bigint` the matching remainder. A plain number on
either side of `/` makes a plain answer, exactly like plain division:
`10 / 4n` and `10n / 4` are both `2.5`, never a silently truncated
`2` — write both sides with `n` for the truncating quotient, or use
`decimal` for exact fractions (`1d / 3d`). Mixed `%` stays exact
(`10 % 4n` is `2n`) because a remainder loses nothing.

Prebound immutable constants: `PI`, `E`, `TAU`, `INF`.

### 2.3 Strings

Strings are UTF-8 text. `len`, indexing, slices, `chars`, `substr`,
`reverse`, and `repeat c in s` count **characters** (code points), not
bytes: `len("héllo")` is 5 and `"héllo"[1]` is `é`. Invalid UTF-8 bytes
are treated as single characters, and `ord` on such a character answers
its byte value (0–255) instead of throwing, so `ord(s[i])` works for
every `i` in any string. Indexing, `substr` and slices into a large
string are O(1) per character after a one-time scan (a lazy byte-offset
cache shared by copies of the string), so a character-indexed pass is
linear, not quadratic. String ordering is bytewise UTF-8 order,
so `"é" < "z"` is false. Case mapping is limited; see §7.3 and §15.

**Bytes** are the raw-data counterpart of strings: an immutable sequence
of byte values 0–255, where NUL and `0xFF` are ordinary data. Write them
as `bytes"hi"` (escapes as in strings, plus `\xNN` for any byte; no
interpolation), `bytes([104, 105])`, `bytes("hi")`, `bytes()` (empty), or
`from_text("hi")`. `len` counts bytes, indexing answers a number
(`bytes"hi"[0]` is 104, negative counts from the end), slices answer
bytes, `+` concatenates bytes with bytes only, `==`/`!=` compare contents
(`bytes"hi" != "hi"` — kinds never cross), ordering is lexicographic by
unsigned byte, and `104 in data` / `bytes"el" in data` test membership.
`repeat b in data`, spread `[...data]`, and comprehensions hand out byte
values. Bytes cannot be changed in place (`data[0] <- 65` throws; build
new bytes). Printing is always the literal form with non-printable bytes
escaped (`bytes"a\0\xff"`), nested or not, so printing can never emit
invalid UTF-8 or hide a NUL. Conversion is explicit: `to_text(data)`
(also `data.to_text()`) checks strict UTF-8 and names the bad byte
position when it fails; `from_text(text)` is the other direction.
`bytes_hex`/`bytes_from_hex` and `bytes_base64`/`bytes_from_base64`
(also `data.hex()` / `data.base64()`, and `hex_encode`/`base64_encode`
accept bytes) convert without any UTF-8 rule. `read_bytes(path)` /
`write_bytes(path, data)` keep every byte exactly (`write_file` /
`append_file` also accept bytes). Hashing accepts bytes wherever it
accepts text (`sha256`, `hmac_sha256`, `pbkdf2_sha256`, std/hash), and
HTTP bodies may be bytes: `http_request` accepts a bytes body and
answers both `body` (text) and `body_bytes` (raw); an `http_serve`
handler receives `body_bytes` and may answer bytes. Bytes have no JSON
form — encode with `bytes_base64`/`bytes_hex` first.

### 2.4 Truthiness

Used by `when`, `unless`, `loop`, `until`, `!`/`not`, `and`/`&&`,
`or`/`||`, the ternary, `assert`, and `bool(x)`:

- **False:** `nil`, `false`, `0`, `""`, `bytes""`, `[]`, `%{}`, and an empty
  set `#{}`.
- **True:** everything else — including `nan`, any range, and any
  function.

### 2.5 Equality and ordering

- `==` / `!=` are structural and deep for arrays, maps, sets, and records,
  including cyclic values: two separately built cyclic values with the
  same shape are equal, and printing/`==` walk values without a depth
  limit (a value nested 100000 deep prints and compares correctly).
- Scalars and ranges compare by value (a range compares start, end,
  inclusive flag, and step). Functions and natives compare by identity:
  `print == print` is true.
- Equality never crosses kinds: `1 == true`, `nil == false`, and
  `"" == false` are all false. `nan != nan` — and because set
  membership is defined by equality, a value containing `nan`
  cannot be a set member (§7.4).
- Ordering `< <= > >=` is defined for number–number, string–string, and
  bytes–bytes only; anything else throws. Comparisons do not chain:
  `1 < 2 < 3` parses left-associatively and then throws because `true < 3`
  compares bool with num.

### 2.6 Printing and `str(x)`

- `print(...)` space-separates its arguments, adds a newline, and returns
  `nil`. `say(...)` is the same (with no arguments it prints an empty
  line); `eprint(...)` writes to stderr.
- Strings print unquoted at the top level and quoted/escaped when nested
  inside an array or map.
- Maps print as `%{"k": v}` with keys in **sorted order** (iteration order
  is the same). Sets print as `#{...}`. Records print as `Point{x: 3, y: 4}`
  (methods skipped). Enum payloads print as `Shape.Circle(2)`; unit
  variants print as the string `Color.Red`.
- A value that contains itself prints with `[...]` / `%{...}` instead of
  crashing.
- Ranges print their real bounds and step: `<range 1 to 3>`, and
  `str(1.5 to 3.5 by 0.5)` is `<range 1.5 to 3.5 by 0.5>` (the step is
  shown whenever it is not 1).
  Functions print as `<fn name>`, `<fn>` (lambda), or `<native fn>`.

### 2.7 `type(x)`, `is`, and annotations

`type(x)` returns one of `nil num str bool arr map set range fn`, the
record name for a record instance, or `"Enum.Variant"` for an enum payload
value. A record *name* itself is just a string (`print(Point)` prints
`Point`, `type(Point)` is `str`); a trait name likewise; an enum name is a
map (`type(Color)` is `map`).

`x is T` checks a type or tag:

- Built-in names: `num str bool arr array map set range fn function nil
  any empty`, plus `x is not empty` (only `empty` may follow `is not`).
- Declared record, enum, and trait names, and qualified variants such as
  `x is Shape.Circle`. A dotted string matches `is EnumName` only when that
  enum is declared and really has that variant.
- An unknown type name throws ("unknown type … in 'is' check"); it is never
  silently `false`.
- `x is any` is always `true`. `x is Trait` is true when the value is a
  record instance whose type has a checked `impl Trait for Record` and the
  instance carries the trait methods; an instance created before the `impl`
  answers `false`.

`x is empty` is true for `nil`, `""`, `[]`, `%{}`, and `#{}`, and false for
numbers, bools, ranges, and functions.

## 3. Bindings and scope

### 3.1 `:=` and `<-`

| Form | Meaning |
|------|---------|
| `x := e` | Bind `x` immutably in the current scope. Error if `x` is already bound in this scope. |
| `x <- e` | Assign the nearest enclosing mutable `x`; if none exists, create a mutable `x` in the current scope. Error if the nearest `x` is immutable. |

Immutability is about the **name**, not the value: `a := [1]; push(a, 2);
a[0] <- 9;` is legal.

```vela
x := 1;        // fixed name
count <- 0;    // mutable name
count <- count + 1;
count += 10;   // compound assignment, §4.3
```

### 3.2 Scope and shadowing

- `{ ... }` is a statement and creates a child scope. `:=` in an inner
  block shadows outer names, including built-ins (`{ len := 5; }` is
  legal).
- Built-ins and `PI`/`E`/`TAU`/`INF` are immutable globals. At top level
  `len <- 5;` throws (it would silently replace the built-in for every
  later function), while `len := 5;` and a declaration named `len`
  shadow it for that module only. Inside a function, `log <- [];`
  creates a **changeable local** that shadows the built-in for the
  rest of that scope — the built-in itself is untouched and visible
  again outside the function, and a user global of the same name
  keeps the usual assignment rules. A parameter named like a built-in
  is a changeable local already.
- `x <- e` where the only enclosing `x` is `:=` throws; where no `x`
  exists, the new binding dies with the block.
- Function, record, enum, and trait declarations and plain imports
  **silently replace** existing names, bypassing `:=` immutability
  (`f() ==> 1; f() ==> 2;` is legal). The "already bound" error applies
  only to `:=`.

### 3.3 Type annotations

`x: num := 5;` and `x: num <- 5;` are checked **once, at binding time
only**: after `z: num <- 5;`, the later `z <- "s";` is legal. Rich
collection annotations go further: the guard travels with the
collection itself, so `scores: arr<num> := [10]; push(scores, "x");`
throws, as do index, field, and slice assignment and `set_add` with a
wrong-typed value — through aliases and function parameters too, and
nested collections (`arr<arr<num>>`) guard their elements. Rebinding a
name to a wholly new collection is a new binding: annotate it again if
the promise should continue. Parameter and return annotations (§6.1) and record
fields (§8.1) are checked at call, return, and construction/assignment
respectively. A `map` annotation rejects sets and vice versa. An
unknown annotation name is not rejected up front; it fails as a
mismatch against the value's type name (`y: Ponit := 5;` throws
"binding type mismatch: expected Ponit, got num").

Annotations can say what is **inside** a value, not just its outer kind:

```vela
scores: arr<num> := [10, 20, 30];        // every element a num
ages: map<str, num> := %{ada: 36};       // every value a num
tags: set<str> := #{"a", "b"};           // every member a str
nick: str? := nil;                       // str or nil
ref: num | str := "A-1042";              // either one
grid: arr<arr<num>> := [[1, 2], [3]];    // nesting composes
table: map<str, arr<num?>> := %{a: [1, nil]};
mixed: arr<num | str> := [1, "two"];
```

- `arr<T>` / `array<T>`, `map<str, T>`, and `set<T>` check **every**
  element, value, and member at the same moments plain annotations are
  checked (binding, call, return, record construction/assignment,
  trait/impl methods, lambdas, variadic `...rest: arr<num>`). An empty
  collection fits any element type. `map<str, T>` accepts only a plain
  map — a record, enum payload, set, or module namespace is rejected
  even though those are stored as maps inside.
- `T?` is `T` or `nil`; `A | B` is either (write a single `|`, not
  `|>`). Both compose with the generic forms and with record, trait,
  and enum names (`arr<Point>`, `Point?`, `arr<Shape.Circle>`).
- Only `arr`, `array`, `map`, and `set` take `<...>`; `arr`/`set` take
  one type, `map` takes two, and the map key type must be `str` (map
  keys are always strings). Anything else is a parse error naming the
  fix (`Point<num>`, `arr<num, str>`, and `map<num, num>` all throw
  with an example of the right spelling).
- A mismatch names the exact spot: `scores: arr<num> := [10, "twenty"]`
  throws "binding type mismatch: expected arr<num>, got arr (element 1:
  expected num, got str)"; map values name their key, set members name
  the member, and nested mismatches give the whole path
  (`element 1, element 1: ...`).
- `is` (§2.7) still takes plain type names only; richer annotations
  are for bindings, parameters, returns, and fields.

### 3.4 Destructuring and tuples

```vela
[a, b] := [1, 2];
[first, ...rest] := [1, 2, 3];        // first = 1, rest = [2, 3]
%{"name": who} := %{"name": "Ada"};   // bare keys also work: %{name: who}
[only, missing := 0, ...tail] := [1]; // only = 1, missing = 0, tail = []
user := %{};
%{name: n := "anon"} := user;         // n = "anon" only if user has no name
%{name := "anon"} := user;            // shorthand: variable takes the key's name
```

A slot may carry a default (`name := expr`). The default fires **only
when the slot is absent** — an index past the end of the array/string,
or a key not in the map. A present `nil` is a real value and stays
`nil`: `%{name: n := "anon"} := %{name: nil}` binds `n` to `nil`, not
`"anon"`. The default expression is evaluated lazily, only when it
fires, left to right, and may use names bound earlier in the same
destructuring (`[a, b := a + 1] := [5]` binds `b` to `6`). Defaults
work with both `:=` (fixed) and `<-` (mutable) destructuring, and a
record may be destructured by field name when the slot has a default
(an absent field fires it). Without a default the old rules stand:
short arrays throw index-out-of-bounds (no `nil` padding); missing map
keys bind `nil`; strings destructure by character. `a, b := ...`
without brackets is a parse error.

Tuples `(1, 2)`, `(1,)`, and `()` are just arrays (`type` is `arr`, they
print as `[1, 2]`). Multi-return is returning an array/tuple and
destructuring it.

## 4. Operators and precedence

### 4.1 Precedence

Tightest binding last. Operands and arguments evaluate left to right.

| Level | Operators | Notes |
|-------|-----------|-------|
| 1 | `+= -= *= /= %=` | assignment, right-associative (`a += b += 3` works) |
| 2 | `cond ? a : b` | ternary; one branch evaluates |
| 3 | `??` | nil-coalescing |
| 4 | `to` / `through` / `by` | range construction |
| 5 | `\|\|` / `or` | |
| 6 | `&&` / `and` | |
| 7 | `\|` | bitwise or |
| 8 | `^` | bitwise xor |
| 9 | `&` | bitwise and |
| 10 | `==` `!=` | |
| 11 | `\|>` | pipe (§6.4) |
| 12 | `< <= > >=`, `in` | `in` does not chain |
| 13 | `is` | |
| 14 | `<<` `>>` | shifts |
| 15 | `+` `-` | |
| 16 | `*` `/` `%` | |
| 17 | unary `-` `!`/`not` `~`, `must` (§6.8) | `must` takes a postfix operand: `must f() + 1` is `(must f()) + 1` |
| 18 | `**` | right-associative; binds tighter than unary minus |
| 19 | index, slice, `.field`, `?.field`, call | postfix |

So `-2 ** 2` is `-4` and `2 ** 3 ** 2` is `512`.

Readable aliases: `and`/`or`/`not` are `&&`/`||`/`!`; `stop`/`next` are
`bail`/`skip`; `ask`/`say` are `readline`/`print`.

### 4.2 Arithmetic and logic

- `+`: number + number; string + string concatenates; **string + anything
  or anything + string concatenates via `str()`** (`"n=" + 42` is `"n=42"`,
  `"x" + [1, "a"]` works), except `nil` on either side throws.
  Array + array throws (use `concat`).
- `-`, `*` need numbers. `/` and `%` by zero throw. `%` is `fmod` (sign of
  the dividend: `-5 % 3` is `-2`). `**` is `pow` with no zero checks
  (`0 ** -1` is `inf`, `(-1) ** 0.5` is `nan`).
- Bitwise `& | ^ << >> ~` need whole numbers in signed 64-bit range;
  fractions, `nan`/`inf`, shifts outside `0..62`, a negative `<<` base, and
  overflowing `<<` are runtime errors, never truncation. `>>` is arithmetic.
- `&&`/`and` and `||`/`or` short-circuit and return a **bool**, not an
  operand. `!`/`not` uses truthiness (§2.4).
- `??` returns the left operand unless it is `nil`: `false ?? 3` is
  `false`, `0 ?? 3` is `0`, `"" ?? 3` is `""`.
- `m?.field` gives `nil` when `m` is `nil` or the field is absent, instead
  of throwing.

### 4.3 Assignment targets

`<-` and compound assignment (`+= -= *= /= %=`) accept a variable or an
index target (`a[i] <- v`, `m["k"] += 1`). `m.x += 1` is a parse error
("invalid assignment target"); write `m.x <- m.x + 1;`. In an index
assignment the right-hand side evaluates before the target index.

### 4.4 Membership: `in`

- Array: membership by deep equality.
- String: substring test (`"ell" in "hello"`).
- Map: key presence; a non-string left side is simply `false`.
- Set: typed membership — `1` and `"1"` (likewise `nil`/`"nil"`,
  `true`/`"true"`) are different members.
- Range: step-aware, with 1e-9 tolerance (`0.6 in (0 to 1 by 0.3)` is true).
- Any other right side throws. The `contains()` built-in covers
  array/string/map/set but does **not** accept ranges.

### 4.5 Indexing, slices, spread

- Indexing is 0-based; negative counts from the end. The index must be a
  whole number (a fractional index throws). Out-of-bounds throws — no
  `nil`, no growth: `a[5] <- 9;` on a 1-element array throws. Strings index
  by character.
- Map index must be a string; a missing key reads as `nil`; index
  assignment creates or updates keys. Record/enum/set fields are
  dot-access only: `p["x"]` throws, so indexing cannot bypass field/type
  checks (§8).
- Slices `xs[a:b:c]` clamp to bounds and accept negative bounds and a
  negative step; bounds/step must be whole numbers — a fraction
  throws, like every whole-number argument (§13), and step 0 throws.
  Slice assignment `a[1:3] <- [9];` splices and can grow or shrink
  the array; a stepped slice assignment writes each stepped slot
  (`a[::2] <- [9, 9];` on `[1, 2, 3, 4]` gives `[9, 2, 9, 4]`).
- Spread `...` in an array literal takes arrays and ranges only; spreading
  a string, set, or map throws. Range spread respects step and direction:
  `[...(0 to 10 by 2)]` is `[0, 2, 4, 6, 8]` and
  `[...(5 through 1 by -1)]` is `[5, 4, 3, 2, 1]`.
- Spread `...` in a **map** literal copies entries in order; later
  entries win on shared keys, and the source is never changed:
  `cfg := %{...defaults, size: 14}` starts from `defaults` and
  overrides `size`, while `%{size: 1, ...defaults}` lets `defaults`
  win. Entries evaluate left to right. The copy is shallow (nested
  values are shared). Spreading a record copies its visible fields
  only — internals and methods never leak in. Spreading a set, array,
  or string into a map throws. Writing the same key out twice in one
  literal is still a duplicate-key error, spread or not; overriding a
  key that arrived by spread is not a duplicate.

## 5. Control flow

Conditions use truthiness (§2.4). `when`/`unless` are statements, not
expressions.

```vela
score := 85;
when score >= 90 { print("A"); }
else when score >= 80 { print("B"); }
else { print("C"); }

done <- false;
unless done { print("still working"); }   // no else allowed
until done { done <- true; }              // no else allowed
loop { bail; }                            // infinite loop
count <- 0;
loop count < 3 { count += 1; }            // while loop
```

- `when cond { } else when cond { } else { }` — a condition is required
  before each `{` except the final `else`.
- `unless cond { }` and `until cond { }` take no `else` (parse error).
- `loop { }` is infinite; `loop cond { }` repeats while `cond` is truthy.

### 5.1 `repeat`

```vela
repeat i from 1 to 5 { print(i); }        // 1 2 3 4 (to excludes the end)
repeat i from 1 through 5 { print(i); }   // 1 2 3 4 5 (through includes it)
repeat i from 5 through 1 by -1 { print(i); }
repeat x in [10, 20] { print(x); }
repeat [k, v] in %{"a": 1} { print(k, v); }
repeat 3 times { print("hi"); }
```

- `repeat i from A to/through B [by S]`: bounds and step are evaluated
  once, must be finite numbers, step ≠ 0. Direction follows the step sign,
  so `repeat i from 5 to 1` with the default step `+1` runs zero times.
  Fractional bounds/steps are allowed. The loop variable is a fresh
  mutable binding per iteration, scoped to the loop.
- `repeat x in coll`:
  - array — a snapshot is taken first; pushing during iteration does not
    extend the loop. `repeat [a, b] in items` destructures each item
    (items must be arrays/pairs; strings throw).
  - map — sorted-key order; `x` is `[key, value]`, or destructure with
    `repeat [k, v] in m` (extra names bind `nil`).
  - range — the stepped values.
  - string — by character.
  - set — yields the members themselves, in sorted order, from a snapshot
    taken first (`repeat x in #{3, 1, 2}` prints `1`, `2`, `3`).
  - flow — pulls one value at a time (§6.7); no snapshot, so an endless
    flow with `stop` inside works. Leaving early closes the flow.
- `repeat N times { }`: `N` may be a literal, a variable, or any
  parenthesised expression (`repeat (len(items)) times { }`), read once;
  the count must be a whole number.

### 5.2 `bail`/`stop`, `skip`/`next`, `defer`

- `bail;`/`stop;` exits the innermost loop; `skip;`/`next;` continues it.
  They work in every loop form, require the `;`, and may not cross a
  function boundary: a lambda inside a loop cannot bail the loop (runtime
  error). Outside a loop they are a runtime error.
- `defer stmt;` runs at exit of the enclosing **block**, last-in-first-out,
  including on `throw` and on `->` return; inside a loop it is
  per-iteration. Every matching defer runs even if one throws. A defer
  error on a normal exit, `->`, `bail`, or `skip` propagates (catchable);
  if an error is already in flight, that error wins and the defer failure
  is named in its message. The body may be a binding, an expression, or a
  block (`defer { ... }`); `defer throw "x";` is a parse error.
- `defer when done stmt;` runs only on a **clean** exit — falling off the
  end, `->` return, `stop`/`bail`, `next`/`skip`. `defer when failed
  stmt;` runs only when an error or `throw` leaves the scope. An error
  caught by a `try` **inside** the scope is a clean exit: `when done`
  runs, `when failed` does not. Plain `defer` runs either way, and all
  three share one last-in-first-out order.
- **Top-level `defer` runs** at the end of the program (and at the end of
  a module's load), including when the program fails: plain and
  `when failed` defers run on failure, plain and `when done` on success.
  When check blocks run (§5.4), they run before top-level defers, and a
  failed check makes the exit a failed one for `when done`/`when failed`.

```vela
trace() ==> {
    print("enter");
    defer print("leave");
    print("work");
    -> "done";
};
print(trace());   // enter / work / leave / done
```

### 5.3 `assert`

`assert(cond, "msg");` and `assert cond, "msg";` both work and fail when
`cond` is falsy. `assert (x) == 6;` is a grouped condition. The message may
be any value (stringified). A failed assert is a runtime error; with no
message it reports "assertion failed".

### 5.4 `check` blocks

```vela
double(x) needs x > 0 promises answer == x * 2 ==> x * 2;

check "double works" {
    assert double(3) == 6;
}
```

`check "name" { ... }` is a test block living beside the code it checks.
It is **skipped on a normal run** and by plain `vela check`; it runs under
`vela test` and `vela check --checks` (§12.1). Only this exact shape is a
check block — `check(...)` calls and a variable named `check` are
untouched. Checks run after the whole program finishes, in the order
written and in the scope where written, so a check may sit above the
function it checks; checks in imported modules run too. Each check prints
`PASS check "name"` or `FAIL check "name": <reason>`, every check runs
even if an earlier one fails, a summary line follows, and any failure
makes the exit code 1. If the program itself fails, its checks do not run.

## 6. Functions

### 6.1 Declaration, lambdas, return

```vela
add(a, b) ==> a + b;                    // expression body, ; required
greet(who) ==> {                        // block body, explicit return
    -> "Hello, " + who + "!";
};
square(n: num) : num ==> n * n;         // typed param + return annotation
double := (x) ==> x * 2;                // lambda
```

- Expression body `name(params) ==> expr;` returns the expression value.
  Block body `name(params) ==> { ... }` returns via `-> e;` (`-> ;`
  returns `nil`); falling off the end returns `nil`. `->` outside a
  function is a runtime error.
- Lambdas `(params) ==> body` are expressions; a single parameter still
  needs parentheses (`x ==> x * 2` is a parse error). Named functions,
  lambdas, and record/impl/trait-default methods may carry a return-type
  annotation (`(x) : num ==> x * 2`), checked at return. Parameter
  annotations are checked at call. Parameters are mutable locals.
- A repeated parameter name is an error when the function is called, not a
  silent shadow.

### 6.2 Defaults and named arguments

```vela
greet(who, greeting := "Hello") ==> greeting + ", " + who + "!";
print(greet("Ada"));                              // Hello, Ada!
print(greet(who := "Grace", greeting := "Hey"));  // Hey, Grace!
```

- Defaults are trailing `param := expr`, evaluated at call time in order,
  and may reference earlier parameters (`f(a, b := a * 2)`), not later
  ones. A required parameter after a defaulted one
  (`f(a := 1, b) ==> [a, b];`) is a clean runtime error at call time —
  defaults must come last.
- Named arguments `f(name := value)` work for user functions, including
  method calls (`p.get(k := 5)` still receives `p` as `self`) and pipes
  (`x |> f(b := 2)` binds `x` to the first parameter and `b` by name;
  spreads in a piped call expand like any other call). Duplicate or
  unknown named arguments throw. Built-in natives take positional
  arguments only: `len(x := [1])` throws naming the mistake (enum
  variant constructors are the exception — they bind by name).

### 6.3 Closures and methods

Closures capture variables by reference (a counter closure works).
Loop-variable capture is per-iteration for `repeat`, but shared for a
manual `loop` counter.

Method sugar: `obj.m(args)` passes `obj` as the first argument iff the
stored function's first parameter is named `self`. This applies to plain
maps as well as records. A detached method (`g := p.get; g();`) requires
explicit `self`. In a record/impl method, `self` is implicit: writing
`get(self)` duplicates it and errors at call time (§8.1).

### 6.4 Pipe

`x |> f` means `f(x)`; `x |> f(y)` means `f(x, y)`. Named arguments in a
piped call bind by name (§6.2), and spreads expand.

### 6.5 Recursion limit

The default maximum call depth is **2000 user-function calls**; native
calls do not count, but each `map`/`filter` callback does. **Tail calls
reuse the frame**: `-> f(args);` as a function's last act (including
mutual recursion and expression bodies) runs in constant stack and does
not count against the limit. Defers run as each tail frame leaves.
A tail call directly inside a `try` in the same function is not
taken, so that `catch` still sees errors from the call; a `try` in
an outer frame does not disable tail calls in deeper frames — the
outer frame stays on the stack under the trampoline, its `catch`
still receives errors, and the deeper tail recursion still runs in
constant stack (so wrapping a tail-recursive call in `try` to catch
the depth limit no longer causes the depth limit). Exceeding it is
a catchable runtime error ("maximum call depth exceeded (limit 2000)")
with a bounded stack print. `set_max_depth(n)` changes the limit at
runtime, clamped between 8 and 4000 (`set_max_depth(5)` yields limit 8,
`set_max_depth(5000)` yields 4000; it cannot disable the limit), and
returns the clamped value actually in force. The argument must be a
whole number — a fraction throws, like every whole-number argument
(§13). `call_depth()` reports the current user-function call depth:
0 at top level, 1 inside one user function; native functions do not
count, user callbacks passed to them do, and a tail call reuses
its caller's frame so it does not raise the count.

### 6.6 Contracts: `needs` and `promises`

```vela
withdraw(balance, amount)
    needs amount > 0, amount <= balance
    promises answer == balance - amount
    ==> balance - amount;
```

Contract clauses sit between the parameters (and return type) and `==>`,
on named functions, lambdas, and record/impl/trait-default methods.
Clauses may repeat, and one clause may list several comma-separated
conditions. Each condition must answer `true` or `false`.

- **`needs` is the caller's obligation.** It is checked after arguments
  (including defaults) are bound and before the body runs, with the
  parameters and the function's closure in scope. If it is false, the
  body never runs and the error blames the caller: "contract broken:
  caller broke 'withdraw' needs … The fault is in the caller".
- **`promises` is the function's obligation.** It is checked after the
  body returns (and after the return-type check), with **`answer` bound
  to the returned value** and the parameters as they were passed — a
  body that mutates its parameters cannot move the goalposts. `answer`
  shadows any parameter literally named `answer`. If it is false, the
  error blames the function and names the answer it gave. Promises are
  not checked when the body throws (there is no answer to judge), and
  they survive tail calls: a tail-calling function's promises bind the
  final answer.
- A clause that cannot be evaluated, or does not answer `true`/`false`,
  is a broken clause and blames whoever wrote it, with the underlying
  error named. Contract failures are ordinary catchable runtime errors
  reported at the call site.
- **Static warnings in `vela check`.** Without running the program,
  `vela check` warns (exit code unchanged) when constant folding or
  interval/range reasoning *proves* a contract problem: a `needs`
  clause that is always false or always true, contradictory `needs`
  ranges (`x > 5, x < 3`), a return/expression body that cannot
  satisfy `promises` given the `needs` ranges, or a call site whose
  constant/range-known arguments provably break the callee's `needs`.
  The reasoning covers relational clauses (`amount <= balance`),
  `x in (1 through 5)` ranges, named arguments and parameter defaults
  at call sites, linear return forms (`answer == balance - amount`
  checked against the returned expression), and promise intervals of
  called functions and record methods. It also propagates across
  calls where that is decidable: a `needs` clause passed on through
  an unguarded straight-line call (`mid(x) ==> inner(x)` where
  `inner` needs `y > 0` makes `mid(-1)` warn), the narrowing a
  returned call's `needs`/`promises` give its arguments and result,
  a `promises answer == x + 1` linear form at the call site, and a
  return whose callee promises contradict the caller's promises
  relationally (`answer > x` returned under `promises answer <= x`).
  Loops contribute invariant ranges: a one-way counter or accumulator
  keeps its starting bound inside the body (`i <- 0; loop i < 10
  { ...; i += 1 }` has `i >= 0` there), `repeat` variables carry
  their bound/step/inclusivity range, literal range/array/set
  elements carry theirs, and code after a `loop` with no `bail`
  knows the condition answered false. Records contribute field
  ranges from their `always` clauses: a construction, field
  assignment, or field default that provably breaks `always` warns,
  reading a field uses its guaranteed range at call sites, methods
  are judged with `self` field ranges, method calls are checked
  against the method's `needs`, and redundant or contradictory
  `always` clauses warn. Intervals expire after branches, loops,
  unknown calls, and assignment expressions that may have changed a
  name or a record field, so sound code stays silent. Anything not
  decidable that way is left to the runtime checks — the static pass
  never guesses.

#### Effects: `touches files, net`

A function may declare which outside-world capabilities it uses, in
the same position as contract clauses:

```vela
save_note(path, text) touches files ==> write_file(path, text);
ask(url) touches net ==> Http.get(url);
both(url, path) touches files, net needs url != "" ==> {
    write_file(path, url);
    -> path;
};
double(x) touches nothing ==> x * 2;
```

The only capabilities are **`files`** and **`net`**; `touches nothing`
promises neither. The clause works on named functions, lambdas,
record/impl/trait methods, trait signatures, and flows
(`flow count() touches nothing { give 1; }`), and combines with
`needs`/`promises` in any order. Unknown capabilities and
`touches nothing` combined with a capability are parse errors.
**No declaration means unchecked**, exactly as before this feature —
declarations are opt-in promises, never required.

A declaration is enforced twice:

- **Statically, when the function is defined.** The body (including
  parameter defaults and contract clauses) is walked and every name
  that can be resolved is resolved: capability builtins by their
  registered native name (so an alias `reader := read_file;` and std
  wrappers such as `Net.connect` / `Http.get` count), namespace
  members, local function values, and undeclared helper functions
  recursively — transitively, where that is statically visible. A
  body that visibly touches more than declared is refused at the
  definition, before the function exists, with a plain error naming
  the capability, the evidence (`read_file at line 4`), and the fix.
- **At runtime, as a backstop.** Every declared frame around a call
  must allow the capability a builtin actually uses, so what the
  static walk cannot see — a function passed in as a parameter, a
  helper defined later, a record method reached through `self` —
  still cannot smuggle access into a `touches nothing` caller. The
  declaration travels with tail calls, like `promises`.

Capability mapping: file builtins (`read_file`, `write_file`,
`list_dir`, `fs_*`, `sqlite_open`/`sqlite_exec`, `save_art`,
`chdir`, `cwd`, `script_dir`, …) are `files`; `http_request`,
`http_serve`, and the `net_*`/`ws_*` natives behind `std/net.vel`
are `net`; `run`/`run_argv` are both (a command can do anything);
an `import` inside a body is `files`. Terminal, clock, randomness,
and environment are deliberately not tracked. A trait signature's
`touches` caps its impls: an impl may declare less, never more, and
an impl that declares nothing inherits the trait's promise.

### 6.7 Flows: lazy generators (`flow` / `give`)

```vela
flow count_from(start) {
    n <- start;
    loop {
        give n;
        n <- n + 1;
    }
}

seen := [];
repeat n in count_from(10) {
    push(seen, n);
    when len(seen) == 4 { stop; }
}
print(seen);                        // [10, 11, 12, 13]
```

- `flow name(params) [: type] [needs ...] { body }` declares a flow.
  Parameters work exactly as in §6.2 (defaults, named arguments,
  `...rest`, type annotations). The optional `: type` after the
  parameters checks **every given value**. `needs` is allowed;
  `promises` is a parse error (a flow gives many values, not one
  answer). `flow` and `give` are contextual (§1.3): only the exact
  shapes `flow name(...) { ... }` and `give expr;` are special, so
  variables named `flow`/`give` keep working.
- **Calling a flow does not run its body.** It answers a flow value
  (`type(x)` is `"flow"`, `x is flow`, prints `<flow name>`). Arity
  and parameter-shape errors are reported at the call, like a
  function; defaults, parameter types, `needs`, and the body run
  lazily on the first pull. Each call is an independent instance with
  its own locals; closures capture by reference as usual (§6.3).
- `give expr;` hands one value to whoever is pulling and pauses the
  body there until the next pull. It is legal anywhere a statement is
  legal **directly in the flow body** (loops, `when`, `try`, nested
  blocks). `give` outside a flow, inside a function called from the
  body, or inside a `defer` is a runtime error naming the fix.
  Falling off the end or `-> ;` finishes the flow; `-> value;` with a
  non-`nil` value is an error (give it instead).
- **Pulling.** `repeat x in flow` (including `repeat [a, b] in flow`
  destructuring), comprehensions, `[...flow]` spread, `f(...flow)`
  call spread, pipes, and the collection builtins `map`/`filter`/
  `reduce`/`sum`/`sorted` (pull to the end) and `any`/`all` (pull
  until decided, then close) all consume flows. Comprehensions and
  spreads build a whole collection, so they pull to the end — an
  endless flow there never finishes (spread/comprehension cap at
  10,000,000 values and then throw, closing the flow). `std/iter`
  functions accept a flow wherever they accept a list.
- `flow.next()` pulls one value by hand and answers
  `%{done: false, value: x}`, or `%{done: true, value: nil}` on the
  pull that finds the end — so giving `nil` is never confused with
  finishing. `flow.done` is true once the flow has finished, been
  closed, or failed. `flow.close()` ends it early (below); closing a
  finished flow is a no-op, and closing a flow that was never pulled
  never runs its body.
- **A flow is single-use.** Pulling again after it finished, was
  closed, or failed — by `next()`, `repeat`, spread, anything — is a
  runtime error ("flow 'x' is already finished — a flow is
  single-use; call x(...) again for a fresh one"), never a silent
  empty sequence. Pulling part-way with `next()` and then repeating
  over the same flow continues where it left off; that is still the
  one use. A flow cannot pull or close itself.
- **Cleanup is `defer`.** Defers in the body run exactly once: on
  exhaustion, on early `stop`/`->` return/error in the consumer
  (which closes the flow), on `flow.close()`, and at program end for
  a flow that was abandoned mid-stream. Closing is a clean end:
  plain and `defer when done` run, `defer when failed` does not, and
  a `try`/`catch` in the body cannot swallow the close. If the body
  fails, plain and `when failed` defers run. A defer failure during
  close propagates to whoever closed it; when an error is already in
  flight, that error wins and the cleanup failure is named in it
  (§5.2). Pipelines clean up innermost-stage first.
- **Errors propagate with their stack.** A `throw` or runtime error
  in the body surfaces at the pull that caused it, catchable there,
  with `stack_trace()` showing the consumer frames above the flow
  frames, like an ordinary call. After a failure the flow is spent.
- A flow has no length or index and cannot be membership-tested
  without consuming it: `len(flow)`, `flow[0]`, `x in flow`,
  `contains(flow, x)`, and `json_stringify(flow)` throw naming the
  consuming alternative (`len([...flow])`, …). Equality is identity.
  Flows are truthy.
- **Cost.** Each pull hands control between the consumer and the
  flow body, so a flow value costs more than a plain loop iteration
  (measured roughly 1–3 µs per value for a trivial body on the
  development machine, versus well under 0.1 µs for a loop step;
  earlier builds paid ~20–120 µs per value in thread wake-ups).
  Flows are for laziness and streaming boundaries; keep plain loops
  inside hot code.
- Limits: at most 1024 flows running (started, not finished) at once
  and 256 flows deep in a pull chain (flows pulling flows); exceeding
  either is a catchable runtime error, not a crash. `spawn_task`,
  `yield_task`, `run_tasks`, `chan_send`, and `chan_recv` inside a
  flow body throw — do that work outside and give the results.
  There is no anonymous flow literal and no flow record method;
  declare a named flow and call it (a method may return one).

### 6.8 `must`: Result propagation

A function whose failure is an expected answer returns a Result from
`std/result.vel`: `Result.ok(value)` or `Result.err("what went
wrong")` — plain maps `%{ok: true, value: ...}` /
`%{ok: false, error: ...}`. Inside another function, **`must`
unwraps an ok result, or returns the err result from the enclosing
function at once**:

```vela
import "std/result.vel" as Result;

parse_age(text) ==> {
    n := try_num(text);
    when n == nil { -> Result.err("age is not a number: " + text); }
    -> Result.ok(n);
};
adult_age(text) ==> {
    age := must parse_age(text);   // err? adult_age answers it now
    when age < 18 { -> Result.err("too young"); }
    -> Result.ok(age);
};
print(adult_age("21"));            // %{"ok": true, "value": 21}
print(adult_age("nope"));          // %{"error": "age is not...", "ok": false}
```

- `must expr` is an expression. Its operand is a postfix chain
  (`must f()`, `must r`, `must results[0]`, `must must f()` for a
  double-wrapped result); operators after it stay outside
  (`must f() + 1` is `(must f()) + 1`, and on err the `+ 1` side —
  including any calls in it — never runs). It works in expression-body
  functions, lambdas, loops, comprehensions, match arms, and ternary
  branches; the enclosing function is the nearest one, so a lambda's
  `must` returns from the lambda.
- On err, **nothing after the `must` runs**: not the rest of the
  expression, statement, loop, or function. Defers run exactly as for
  a plain `->` return (plain and `defer when done` run, `defer when
  failed` does not — this is a return, not a failure), and
  `try`/`catch` does **not** catch it. The err map is returned
  untouched, so the original error message reaches the caller as
  written. A `must` inside a `defer` replaces the pending return,
  like `->` inside a defer.
- The operand must be exactly a Result shape. A non-Result, or a
  forged/half-built map (`%{ok: true}` with no value, both `value`
  and `error`, extra keys), is a plain runtime error naming the fix —
  never quietly read as ok or err (the same rule `std/result`'s own
  readers enforce). `must Result.ok(nil)` unwraps to `nil`.
- `must` outside a function is a runtime error (checked before the
  operand runs, so its side effects never fire): at top level, check
  `r.ok` yourself or use `Result.unwrap(r)`. It is likewise an error
  inside a `needs`/`promises`/`always` clause or a parameter/field
  default, where there is no enclosing function to return from. In a
  flow body (§6.7) an ok result unwraps, but an err is a runtime
  error — a flow gives many values and has no single answer to hand
  the err back as.
- `must` is contextual (§1.3), not a keyword: only `must` directly
  before a value is the operator, so `must := 5;`, `must(x)`,
  `must[0]`, `must + 1`, and `print(must)` keep meaning your own
  `must`. A parenthesised operand is therefore a call — write
  `must f()`, not `must (f())`.

## 7. Collections and strings

### 7.1 Arrays

`[1, 2, 3]`, spread `[0, ...xs, 9]`, indexing/slices per §4.5. `push(xs, v)`
mutates in place and returns `nil`; `pop(xs)` removes and returns the last
element and throws on an empty array. `sorted`, `reverse`, `map`, `filter`
and friends return new arrays (§13). Array `+` array throws; use `concat`.

### 7.2 Maps

`%{name: "Ada", "age": 36}` — bare keys become strings. Read with `m.name`
or `m["name"]`; a missing key reads as `nil` (and `m?.name` also gives
`nil`). Assign with `m["name"] <- v;` or `m.name <- v;` (index assignment
creates keys). Keys are always text — a numeric key (`m[1]`,
`%{1: "a"}`) throws — so numeric-looking keys are strings and sort
as text: `keys(%{"1": a, "10": b, "2": c})` is `["1", "10", "2"]`,
and JSON keeps them as string keys in that order. Keys iterate and
print in sorted (text) order. `keys(m)`, `values(m)`, and
`has(m, k)` work on maps; on a set, `keys`/`values` give its
members (copies, §7.4), never the internal encoding, and internal
marker keys on records/enums stay hidden. `map_delete(m, "key")`
removes a key **in place** (aliases see it) and returns `true` when
a key was removed, `false` when it was not there; on a set it
throws pointing at `set_remove`, and on records/enums/modules/
handles it throws because their shape is fixed. `std/map`
`remove(m, key)` is the same operation; `omit` is the copying
version.

### 7.3 Strings

Character-based operations: `len`, indexing, slices, `chars`, `substr`,
`reverse`, iteration (§2.3). Concatenation with `+` (§4.2) and
interpolation (§1.5). `upper`/`lower` (and `to_upper`/`to_lower`) map
ASCII, Latin-1, Greek, and Cyrillic letters (including `ÿ`→`Ÿ`, `ς`→`Σ`,
`ё`→`Ё`, Greek tonos, Ukrainian `є/і/ї/ґ`, and `ẞ`→`ß` on lower).
Characters whose case change is not one-to-one (`ß`, `İ`) are left
unchanged, and so is everything outside those ranges (Latin Extended
`ǆ`/`ı`, ligatures `ﬀ`), so `upper`/`lower` never change a string's
character count. Invalid UTF-8 bytes pass through byte-for-byte, never
reinterpreted as code points. Mapping is locale-independent
(`upper("i")` is `I`). `trim` strips Unicode whitespace (the
White_Space property, the same set regex `\s` matches — no-break space,
ideographic space, line/paragraph separators; zero-width space is not
whitespace and is kept). Full string built-ins are in §13.4.

### 7.4 Sets

`#{1, 2, 3}` or `set(1, 2, 3)`. Membership is typed (`1` ≠ `"1"`) and
by contents for lists/maps/records. A set holds a **snapshot** of each
member, taken when the member goes in, and hands out a fresh copy when
a member comes out (`repeat x in s`, comprehensions, `[...s]`,
`keys(s)`/`values(s)`): mutating the original afterwards — or mutating
what you read back — never rewrites the set behind its membership
(`xs <- [1, 2]; s := #{xs}; push(xs, 3);` leaves `s` as `#{[1, 2]}`).
The same number written two ways is one member when the values compare
equal (`#{2.5, 2.5d}` has one member; `1`, `1n`, and `1d` likewise).
`set_add(s, v)` / `set_remove(s, v)` mutate in place **and return the
set**; `set_has(s, v)` tests membership; `union`/`intersect`/`difference`
(aliases `set_union`/`set_intersect`/`set_difference`) return new sets.
Sets have a fixed shape: a set cannot gain fields; change it only with
`set_add`/`set_remove`; an empty set is falsy (§2.4) and `len(s)` is
the member count. A value containing `nan` — itself, or nested in a
list/map/tensor/range — cannot be a member: `nan != nan`, so
membership could never agree with `==`, and `#{nan}`, `set(nan)`, and
`set_add(s, nan)` throw (like `group_by` rejecting `nan` keys).
Testing for it still answers plainly: `set_has(s, nan)`, `nan in s`,
and `contains(s, nan)` are `false`, and `unique` keeps every `nan`
(each is unequal to the next).

### 7.5 Ranges

`A to B` excludes `B`; `A through B` includes it; `[by S]` sets the step
(default `1`, may be fractional or negative, never 0; bounds and step must
be finite numbers). `range(end)`, `range(start, end)`, and
`range(start, end, step)` build the same value (always exclusive-end).
Ranges support `len`, `repeat x in r`, spread, and step-aware `in`;
`len`, spread, and `repeat` agree on the count, fractional steps
included (`len(0 to 0.9 by 0.3)` is 3, matching the spread).

## 8. Records, enums, traits, and match

### 8.1 Records

```vela
record Point {
    x: num,
    y: num,
    dist() ==> sqrt(self.x ** 2 + self.y ** 2),
}
p := new Point{x: 3, y: 4};
print(p.x, p.dist());
p.x <- 10;              // typed field assignment
```

- Construction `new Point{...}` requires exactly the declared fields: a
  missing (without a default, §14A), unknown, duplicate, or
  wrongly-typed field is a runtime error. Fields may declare defaults
  (`role: str := "member"`, §14A).
- Records have a fixed shape and dot-access only: reading or writing an
  undeclared field throws and lists the real fields; `p["x"]` throws;
  `p?.nope` still gives `nil`. Assigning a declared field checks its type.
- **`always` invariants.** `always <condition>` inside a record body
  (repeatable) must hold for every instance: it is checked at
  construction (including spread construction) and after **every** field
  assignment, including assignments inside methods. Fields are in scope
  by their bare names and the record itself as `self`
  (`always balance >= 0`, `always lo <= hi`, `always self.v >= 0`). A
  construction that breaks it throws and no record escapes; a field
  assignment that breaks it throws **and is rolled back**, so a record
  is never left broken. The error names the record and its field values.
  An `always` clause must only read the record: one that (through a
  method) assigns to the same record while it is being checked fails
  cleanly instead of recursing. A field or method actually named
  `always` (`always: num`, `always() ==> ...`) still parses as one.
  Redeclaring a record replaces its invariants for new instances; old
  instances keep the invariant they were constructed under. Mutating a
  list/map held in a field (`push(r.items, x)`) is not a field assignment
  and does not recheck until the next field assignment or construction.
- Methods get implicit `self`. A field/method name clash, duplicate
  fields, and duplicate methods throw at declaration. An empty record
  declaration is legal.
- Record and trait declarations are scoped like other names: a
  declaration inside a block or function shadows an outer one there and
  never leaks out or clobbers it. Redeclaring in the same scope replaces
  the type (keeping earlier impl methods and trait impls); old instances
  are then not `is` the new type. `impl Point { ... }` (§8.4) adds
  methods only to instances constructed **after** the impl.
- Type annotations accept every name `is` accepts — record, trait, and
  enum (payload and unit variant) types work in bindings, parameters,
  return types, and record fields — plus the richer forms of §3.3
  (`arr<str>`, `map<str, num>`, `str?`, `num | str`) in all of those
  places, field defaults included.

### 8.2 Forged shapes (known limit)

Sets, records, and enum payloads are represented internally as maps with
marker keys (`__set`, `__record`, `__tag`/`__enum`) carrying unforgeable
tokens. A hand-written map such as `%{__set: true, "a": 1}` — including
one parsed from JSON — stays a plain map: it prints as a map, `len`
counts both keys, and it is not a set. Marker keys are hidden from
printing, `keys`, and iteration on real sets/records/enums. Still avoid
`__`-prefixed keys in your own maps; they are reserved for the runtime.

### 8.3 Enums

```vela
enum Color { Red, Green }
enum Shape { Circle(r), Rect(w, h) }
print(Color.Red);            // Color.Red (a plain string)
c := Shape.Circle(2);
print(c, c.r);               // Shape.Circle(2)  2
```

- Unit variants are plain strings (`"Color.Red"`). Payload variants are
  constructors returning values with named and positional fields.
- Accessing an undeclared variant is an error. Enum values have a fixed
  shape and cannot gain fields. Duplicate variants/fields throw; an
  empty enum is legal. `type(Shape.Circle(2))` is `"Shape.Circle"`;
  iteration, `len`, and `keys` show only the named payload fields.
  `Shape.Circle(2) is Shape.Circle` and `Color.Red is Color.Red` are
  both `true`.

### 8.4 Traits and impl

```vela
trait Greeter {
    name() : str,
    greet(prefix: str) : str ==> prefix + ", " + self.name() + "!",
}
record Driver { who: str }
impl Greeter for Driver {
    name() ==> self.who,          // greet is inherited from the trait
}
impl Driver {
    shout() ==> self.greet("HEY"),
}
print(new Driver{who: "Ada"}.greet("Hello"));   // Hello, Ada!
```

- A trait method may carry a **default body** (`greet(...) ==> ...`, or a
  block). An impl that omits it inherits the default, which may call the
  trait's required methods through `self`. An impl method, or a method
  already on the record, overrides the default. A required method with no
  default and no impl/record method throws, naming the trait signature.
- `impl T for P { ... }` checks the whole signature, not just names:
  arity, parameter names (named arguments make them part of the call),
  variadic/default shape, and annotations. An impl that omits an
  annotation inherits the trait's, so calls are still type-checked; a
  conflicting parameter or return annotation throws. Defining a method
  the trait does not declare throws (use `impl P { ... }` for extra
  methods), and one record may implement a trait only once.
- `impl P { ... }` adds methods to a record directly. An impl method that
  clashes with a field, duplicates another method in the same impl, or
  would replace an existing record method throws — nothing is silently
  overwritten. `x is T` tests trait membership (§2.7). Method return
  annotations are written before `==>` everywhere:
  `show() : str ==> "..."`.
- **Plus is the only operator overload**, and it is same-record only:

  ```vela
  record Vec { x: num, y: num }
  impl Plus for Vec {
      plus(other: Vec) : Vec ==> new Vec{x: self.x + other.x, y: self.y + other.y},
  }
  total := new Vec{x: 3, y: 4} + new Vec{x: 1, y: 2};   // Vec{x: 4, y: 6}
  ```

  `Plus` needs no declaration (declaring `trait Plus` is allowed only
  with exactly `plus(other)`). `a + b` and `a += b` call `plus` only when
  both sides are the same record with a checked `impl Plus`; the result
  must be that record too, or it throws. A plain `plus` method without
  `impl Plus` is an ordinary method and `+` never calls it. There is
  **no `==` overload** (equality is always structural) and no other
  operator overload. Built-in types cannot gain trait or operator impls
  (`impl Plus for num` throws): `+` on numbers and strings is fixed and
  cannot be redefined.

### 8.5 Match

`match` is an expression. Subject form, subjectless (condition) form,
guards, and block or expression arms:

```vela
enum Status { Ok, Warn, Error }
enum Shape { Circle(r), Rect(w, h) }
score := 85;

describe(s) ==> match s {
    Status.Ok | Status.Warn => "fine",
    Status.Error => "failed",
};

grade := match score {
    90 through 100 => "A",
    80 through 89 => "B",
    0 to 80 => "keep practising",
    _ => "not a score",
};

classify(v) ==> match v {
    0 => "zero",
    n when n < 0 => "negative",
    [x] => "singleton " + str(x),
    [h, ...t] => "list head=" + str(h),
    %{kind: "user", name: n} => "user:" + n,
    Shape.Circle(r) => "circle " + str(r),
    _ => "other",
};
```

Patterns: literals (including negative numbers), `_`, bindings, array
`[a, ...rest]`, map `%{key: pat}`, enum `Shape.Circle(r)`, unit-variant
`Color.Red`, **or-patterns** joined with `|` (`Status.Ok | Status.Warn`,
`1 | 2 | 3`, nested too), and **range patterns** in Vela's range words
(`0 through 89` includes 89; `0 to 90` stops before 90; bounds are number
literals, smaller first). No matching arm throws. A block arm may `->`
return from the enclosing function.

Exhaustiveness:

- A match whose arms reference an enum, or whose subject is an enum
  value, must cover **every variant** of that enum or end in an
  unguarded catch-all (`_` or a binding). Otherwise it throws naming the
  missing variants: `non-exhaustive match on Status — missing
  Status.Warn, Status.Error`. A payload variant counts as covered only
  by an unguarded arm whose payload patterns all match anything
  (`Shape.Circle(r)` covers Circle; `Shape.Circle(0)` and a guarded
  `Shape.Circle(r) when r > 0` do not).
- Bool matches are the same: cover `true` and `false`, or add a
  catch-all; the error names the missing value (`missing false`).
- `vela check file.vel` reports the same non-exhaustiveness statically
  when the enum is declared earlier in the file, plus **unreachable
  arms** (an arm after `_`, a duplicate literal/variant, a range already
  covered by earlier ranges, a dead or-pattern alternative), each with
  its line, and exits non-zero. Running the program does not warn about
  unreachable arms; they simply never run.

Match honesty rules:

- A map pattern key that is absent does not match (a present `nil` does).
- An enum pattern with the wrong payload count simply does not match
  (a later arm with the right count can still win); an unknown enum or
  variant name in a pattern — unit variant (`E.Z`) included, nested
  and in or-patterns too — is a runtime error, because it is always a
  typo, and `vela check` reports it when the enum is declared earlier
  in the file. A quoted `"E.Z"` is a plain string pattern, not an enum
  pattern, and never errors this way. Enum constructors bind named arguments by name
  (`Rect(h := 4, w := 3)`), and unknown/duplicate names throw.
- A name bound twice in one pattern must match the same value both times
  (`[a, a]` matches `[1, 1]`, not `[1, 2]`). Every or-pattern alternative
  must bind the same names, and a failed alternative leaves no bindings
  behind for the next one.
- A guard that cannot compare its value (e.g. `n < 0` when `n` is a list)
  skips the arm; a guard mistake such as an undefined name is a runtime
  error, not a silent skip.

## 9. Modules

```vela
import "std/list.vel";                    // all exports injected
import "std/list.vel" as L;               // namespace map: L.head(xs)
import { head, tail } from "std/list.vel"; // selective; missing export throws
```

- Resolution, in order: (1) relative to the importing file's directory,
  (2) relative to the current working directory, (3) each directory in
  the `VELA_PATH` environment variable (colon-separated, like `PATH`),
  (4) relative to the directory containing the `vela` executable. The
  last step is how `import "std/list.vel"` works from any project
  folder, as long as `std/` sits beside the binary — no copying, no
  running from the repo root. A local `std/` beside your file shadows
  the bundled one (rule 1 wins). Absolute paths are allowed; there is
  no `.vel` extension inference. Importing a directory is an error,
  and a missing module's error lists every place searched.
- Modules execute once and are cached by resolved path. Circular imports
  are a runtime error — including a module importing the main program
  back, which does not re-execute it. A syntax or runtime error while a
  module loads names the module and its line (`in module 'x.vel' line
  3: ...`) and is catchable with `try`/`catch`; an error inside a
  module function reports the call-site line and names the module file
  and line in the message. Selective import cannot take `_`-private
  names.
- A module's scope is a child of the globals: built-ins are visible, the
  importer's locals are not. There is no export keyword; every top-level
  name except `_`-prefixed ones is exported (`_`-names are private to
  their module in namespace, selective, and bare imports alike).
- Reading a member a module does not export is an error naming the
  module and member, with a did-you-mean suggestion when a close public
  name exists (`Heap.make` suggests `make_heap`); `_`-private names
  error the same way. `Heap?.make` answers `nil` and `has(Heap, "make")`
  answers `false` for code that probes. Plain maps still answer `nil`
  for a missing key — only module namespaces are strict.
- Plain `import "path";` injects exports into the current scope as
  immutable names, silently overwriting existing names (importing std/list
  overwrites a user's `head`). `import "path" as Name;` binds a plain
  **mutable** map (`L.head <- 5;` works). Importing the same module under
  two names gives two namespace maps that do not compare equal.

### 9.1 `borrow`: calling native libraries (FFI)

```vela
borrow "m" as M {
    sqrt(x: num): num;
    pow(x: num, y: num): num;
}
borrow "c" as C {
    strlen(s: str): int;
    printf(fmt: str, rest: int32, ratio: num, word: str): int32;
}
print(M.sqrt(144), M.pow(2, 10), C.strlen("hello"));
C.printf("%d %.1f %s\n", 42, 3.5, "typed tail");
```

`borrow "name" as Name { signatures }` loads a native shared library
(`"m"` finds `libm.so`/`libm.so.6`/`libm.dylib`, and on Windows the
Universal CRT `ucrtbase.dll`; a name containing `/`, `.so`, `.dylib`,
or `.dll` is used as a path) and binds `Name` to a namespace of
callable functions, one per signature. Every parameter needs an
explicit type; the return type defaults to `void`. At most 8 named
parameters, but a `shape` carries as many fields as it needs, so a
signature can pass far more than 8 register/stack slots (at most 64
eightbytes of arguments in total).

| Type | C meaning |
|------|-----------|
| `num` | `double` |
| `int` | signed 64-bit integer (`int64_t` / `long` / `size_t` on 64-bit platforms) — **not** 32-bit C `int`; declare C-`int` functions `int32` |
| `str` | in: NUL-terminated `const char*` copy (a Vela string holding a NUL throws — declare `bytes`); out: `char*` copied up to its NUL |
| `bytes` | in: `const unsigned char*` to the buffer plus a trailing NUL (pass `len(data)` as an `int` parameter when C needs the length); out: `unsigned char*` copied up to its NUL. The buffer is a copy: C writing through it (like `snprintf` into a `bytes`) does not change your value |
| `void` | return only; the call answers `nil` |
| `int32` | C `int` (signed 32-bit), range-checked on the way in and out — a value outside -2147483648..2147483647 throws instead of wrapping |
| `arr<int>` / `arr<int32>` / `arr<num>` | parameter only: copied into a C array before the call and copied back after, so a C function that writes through the pointer (like `qsort`) updates your list |
| `shape { quot: int32, rem: int32 }` | a C struct by value, leaf fields `num`/`int`/`int32`, at most 128 bytes; passed as a Vela map, answered as a map. Missing, extra, or wrong-typed fields throw by name |
| `fn(*int, *int): int32` | a callback: C calls your Vela function during the borrowed call. `*int`/`*int32`/`*num` mean C passes an address and your function receives the value (the `qsort` compare shape); plain `num`/`int`/`int32`/`str`/`bytes` parameters and `num`/`int`/`int32`/`void` returns also work. At most 4 callback parameters |

**Variadic functions.** A parameter named `rest` starts the `...`
tail: it and every parameter after it declare one tail argument
each, with its exact type, as in the `printf` signature above
(`"%d %.1f %s"`). `rest` is a reserved parameter name in borrow
signatures and needs at least one fixed parameter before it. A call
passes the fixed parameters plus any prefix of the declared tail —
omitting trailing tail arguments is fine, passing more than
declared throws, because Vela will not guess a tail argument's C
type. A second tail shape for the same function goes in another
borrow block under another name. Tail arguments are `num`, `int`,
`int32`, `str`, `bytes`, or `shape { ... }`; `arr<...>` and
callbacks in the tail are named errors. Named arguments fill the
declared tail exactly; the prefix form is positional. Format
specifiers are the platform C library's: an `int` tail argument is
`%lld` everywhere (`%ld` only where C `long` is 64-bit), an `int32`
is `%d`, a `num` is `%f`.

**Nested and larger shapes.** Field paths join with `__`:
`shape { origin__x: int, origin__y: int, tags__0: int32,
tags__1: int32 }` is the Vela map `%{origin: %{x: ..., y: ...},
tags: [..., ...]}` and lays out exactly like the C struct
`{ struct { long x, y; } origin; int tags[2]; }`, nested trailing
padding and array stride included. List places run from 0 with no
gaps and every place holds the same fields and types, like a C
array; a name that is both a leaf and a nested map/list, a list
mixed with a map, and shapes over 128 bytes are named errors at
borrow time. Shapes travel by the real platform rules: on System V
x86-64 a shape of at most 16 bytes rides in registers (the whole
shape goes on the stack if either register class is full), a larger
shape goes on the stack, and a larger return comes back through a
hidden pointer — glibc's `mallinfo2` answering its 80-byte struct
and `fopencookie` taking its 32-byte struct are the proof cases. On
Windows x64 a shape of at most 8 bytes rides in a general register
as raw bits and anything larger is passed by reference to a copy
that lives for the call, returns likewise through a hidden pointer.

There is no pointer type in Vela: no address can be named, stored,
or done arithmetic on, and a returned `str`/`bytes` is a copy — the
C side keeps ownership and Vela never frees a borrowed pointer (a
null return throws plainly). No out-parameters beyond the
`arr<...>` copy-back. A callback lives only for the duration of the
borrowed call, on the calling thread: if C stores it and calls
later, or calls from another thread, it answers a default (0)
instead of running Vela code on a dead frame. If your callback
throws, the error cannot unwind through C, so it is kept and
re-thrown to you once the borrowed call returns; later callback
invocations in that call answer 0 without running your code.
Text/bytes/list/callback shape leaves and text/bytes callback
returns are named errors, not silent misreads. Arguments are
checked against the signature before the call (wrong count/type
throws naming the signature and the fix); named arguments work by
parameter name. A missing library throws listing every name tried;
a missing function throws naming it. The library stays loaded for
the life of the process. A wrong signature is still the caller's
fault, exactly as in C — `borrow` is explicit trust in a native
library, so only borrow libraries and signatures checked against
their headers.

Platform reach: variadic tails, shapes over 16 bytes, and
signatures over 8 slots need the x86-64 calling rules (System V or
Windows) and throw a named platform limit elsewhere, where borrow
still carries fixed signatures of at most 8 slots with shapes up to
16 bytes (mixed integer/`num` two-slot shapes are x86-64 only
there too). Windows borrow needs the 64-bit MinGW build
(`LoadLibraryA`/`GetProcAddress`, `"c"`/`"m"` mapping to the
Universal CRT); other Windows builds refuse `borrow` by name.

## 10. Errors

### 10.1 `throw` / `try` / `catch`

```vela
try {
    throw 404;
} catch e {
    print("caught:", e);
}
try {
    print(len(5));
} catch e {
    print("runtime error:", e);
}
```

`throw e;` raises any value. `try { } catch e { }` binds a thrown value
as-is (any type) and a runtime error as its message **string**. `catch { }`
without a name discards it. Division/modulo by zero, failed asserts, and
the other runtime errors in this SPEC are all catchable this way. One
thing `catch` never sees is a `must` err (§6.8): that is a return from
the enclosing function, not a throw.

### 10.2 Error report format

An uncaught error prints to stderr and the process exits 1:

```
Runtime error on line 1

    1 |     x := undefined_name + 1;
      |          ^

  What happened: undefined variable 'undefined_name' — create it first with := (fixed) or <- (changeable)
  How to fix:    Check the spelling, or create the name first:  x := value;  (fixed)  or  x <- value;  (changeable).
```

- Header: `Syntax error`, `Runtime error`, or `Your program threw an
  error`, with the line number when known.
- The source line, then a caret under the failing expression: the
  undefined name, the operator whose operands are wrong, the callee
  of a failing call, the reserved word, and so on — in the tree-walker
  and the bytecode VM alike. When no exact column is known the caret
  falls back to the first non-whitespace character. Tabs expand to
  spaces so the caret stays aligned, and a line over 160 characters
  is shown as a window around the caret.
- `What happened:` with the specific cause (including operand types for
  operator errors).
- `How to fix:` **when a hint matches the message** — hints cover indexing,
  `in`, fields, `is`, JSON, bitwise, sorted compare, enum arity, duplicate
  parameters, unknown record/trait, slices, and asserts, but many errors
  (e.g. `len(5)`, type-annotation mismatches) get no hint. Hints are
  best-effort, not guaranteed.
- A bounded call stack ("Called from (oldest first):") when more than one
  frame is active, elided past 12 frames.
- Exceptions: top-level `->`/`bail`/`skip` errors show no line or source at
  all. Errors raised inside an imported module show "(inside a library
  function)" with no source line, because only the main file's lines are
  kept (§15).

### 10.3 Conversions that throw vs return `nil`

`num(x)` throws on failure; `try_num(x)` returns `nil`. Both accept more
than strings: `num(true)` is 1, `num("0x10")` is 16 and `num("inf")` is
`inf` (C `stod` syntax), `try_num(nil)` and `try_num([])` are `nil`.

## 11. Drawing (art)

```vela
draw 300 by 300 {
    ground("#1a1a2e");
    ink("#e94560");
    no_edge();
    circle(150, 150, 100);
}
save_art("art_hello.bmp");
```

or equivalently `canvas(300, 300);` followed by the same calls. There is
one global canvas, 1..8192 per side, origin top-left with y down, default
dark ground. Drawing before `canvas(...)`/`draw` throws "no canvas".

- State: `ground`/`paper` (background), `ink`/`paint` (fill), `edge`
  (stroke colour), `edge_w` (stroke width), `no_ink`, `no_edge`,
  `gradient`, `gradient_h`.
- Shapes: `dot`, `line`, `box`, `circle` (size is the **diameter**),
  `ellipse`, `tri`, `poly`. Coordinates truncate fractions.
- Colours: `"#rgb"`, `"#rrggbb[aa]"`, a gray number, `[r, g, b[, a]]`,
  `rgb(r, g, b)` / `rgba(r, g, b, a)`, or separate r, g, b[, a] arguments.
  Components clamp; invalid hex digits silently become 0.
- `noise(x[, y])` is deterministic in [0, 1). `art_pixel` /
  `art_get_pixel` read/write single pixels; `art_width()` / `art_height()`
  report the canvas size.
- `save_art(path)` writes BMP or PPM by extension and returns the path
  written; a `.png` name silently writes and returns the `.bmp` name.

Full signatures are in §13.9.

## 12. Command line and REPL

### 12.1 CLI

```
./vela                      REPL
./vela file.vel [args...]   run a program; args() returns the args
./vela file.vel -- args     args after -- may start with '-'
./vela check file.vel       static diagnostics, do not run: undefined
                            variables, := redeclaration and non-exhaustive
                            matches are errors (exit 1); unreachable arms
                            and contract warnings (§6.6) exit 0
./vela check --strict file.vel  warnings fail too (exit 1)
./vela check --checks file.vel  run the file, then its check blocks (§5.4)
./vela test [dir|file.vel]  run *_test.vel / test_*.vel files and .vel
                            files with top-level check blocks, checks on
./vela --tokens file.vel    dump line + lexeme per token
./vela --vm file.vel        bytecode VM on (the default; §12.3)
./vela --no-vm file.vel     tree-walk only (VELA_VM=0 does the same)
./vela --vm-stats file.vel  print VM compile/fallback counts after running
./vela --version            (also -V) prints "Vela 1.10.0"
./vela --help               (also -h)
```

Once the program file is named, **every** following argument belongs
to the program — `vela prog.vel --help --version --no-vm` passes all
three to `args()`; interpreter flags count only before the file, or
before a `--` that names the file next (`vela -- prog.vel --help`).
Before the file, an unknown `-x` option is an error. Exit codes: 0 on
success, 1 on any parse/runtime/thrown error, unknown option, or missing
file, or the code given to `exit(n)`. Errors go to stderr.
`vela build app.vel --name MyApp` packages a standalone app (the
interpreter plus the bundled program; not native compilation).
Every subcommand accepts `--help` (stdout, exit 0), and
`vela --tokens -e "code"` dumps tokens for a command-line program.

### 12.2 REPL

`./vela` with no file starts a REPL with a persistent interpreter:
bindings survive across lines, multi-line input continues while braces are
unbalanced or a string is open, the trailing `;` is optional, and
expression results are echoed when non-`nil`. Commands: `.help` (also `:help`), `.vars`
(hides natives, constants, and `__` names), `.type <expr>`,
`.load <file>`, `.clear`, and `exit`/`quit`.

### 12.3 Execution engines: bytecode VM and tree-walker

Programs run on a stack-machine bytecode VM by default. Dispatch is
transparent and per function, plus the main program's top level: a
function whose body compiles runs on the VM; a function the compiler
does not handle falls back to the tree-walking interpreter for that
whole function, with identical semantics, errors, and output.
`--vm` selects the VM explicitly, `--no-vm` or `VELA_VM=0` selects
pure tree-walking, and `--vm-stats` (or `VELA_VM_STATS=1`) prints how
many functions compiled, compiled with tree-walk subtrees, or fell
back. The debugger always tree-walks; the REPL tree-walks top-level
lines but VM-compiles functions defined there; module top levels
tree-walk while their functions VM-compile.

The VM compiles the core language natively: literals, slot-indexed
locals, arithmetic/comparison/logic (including `and`/`or`/`??`
short-circuit), jumps for `when`/`unless`/ternary, calls including
recursion and tail calls (through ternary and `??` branches too),
closures with by-reference captured variables (upvalue cells),
lists/maps/sets and spread, indexing and field access, assignment
operators, `repeat`/`until` loops with `bail`/`skip`, `try`/`catch`,
`throw`, `assert`, `must`, pipes, string interpolation, and ranges.
Exotic sub-expressions — `match`, comprehensions, slices, `is`,
`peek`, record construction, destructuring defaults, named/spread
call arguments — compile to a tree-walk step for that subtree with
only the locals/upvalues that subtree references materialized and
synced back, so surrounding VM code keeps its speed even in a
function with many locals. Slice assignment likewise runs as one
tree-walk statement step with referenced locals synced back.
Assigning to a `:=` (immutable) local with `<-` or an assignment
operator, or redeclaring it with `:=` in the same scope, is a
runtime error when that statement is reached; its presence in a
branch does not push the whole function off the VM. Statements with
no VM form (`defer`, `give`, `check`, record/enum/trait/impl
declarations, `import`, `draw`, `borrow`) make the enclosing
function fall back; as direct statements at the main program's top
level they run as tree-walk statements in the global scope, while
an exotic statement nested inside a top-level block makes the whole
top level fall back. A nested function that references a name its
enclosing function declares later also falls back, because the
tree-walker's captured-environment lookup cannot be reproduced with
slots.

Both engines share the same operator, field, index, type-check, and
call machinery, and `audit-tests/vm_test.sh` differentially compares
VM and tree-walk output over an examples subset, generated programs,
and `audit-tests/vm_suite.vel`. There is no user-visible bytecode
file format; compilation happens in memory on first call.

## 13. Built-in functions

All natives, plus the constants `PI`, `E`, `TAU`, `INF`, are immutable
globals. Natives validate their own arguments. A non-variadic native
rejects extra arguments (`now(1)`, `args(1)`, `json_stringify(1, 2)`
all throw); only documented variadic signatures (`print`, `set`,
`concat`, `spawn_task`, …) take any count. An argument that names a
count, size, width, index, axis, or seed must be a **whole number**:
a fraction throws instead of silently truncating — indexing, slices,
`chunks`/`windows` size, `pad_*` width, `gcd`/`lcm`/`is_prime`,
`substr`, tensor axes, `set_seed`, and `set_max_depth` all follow
this one rule (round explicitly with `floor`/`round` first).
Continuous quantities stay fractional where they are meaningful
(sleep seconds, range bounds/step); art coordinates rasterize
(§11). Named arguments to natives throw (§6.2). Unless noted, a
wrong type/arity throws a runtime error naming the expectation.

### 13.1 Core, IO, and program

| Signature | Behaviour |
|-----------|-----------|
| `print(...)` | Space-separated args + newline to stdout; returns `nil` |
| `eprint(...)` | Like `print`, to stderr |
| `peek(value[, "label"])` | Debug print: writes `file:line: [label: ]expr = value` to stderr and **returns the value unchanged**, so it can sit inside an expression or a pipe (`total \|> peek`, `total \|> peek("sum")`). The value is evaluated once and returned as-is (not a copy); strings print quoted. A user's own `peek` (variable, function, or selective import such as `std/stack`'s) shadows the built-in and is called normally. A saved reference (`f := peek; f(x)`) prints without file/line/expr |
| `say(...)` | Alias of `print`; no args prints an empty line |
| `readline([prompt])` / `ask([prompt])` | Read a line from stdin; `nil` at EOF |
| `len(x)` | Characters (string), bytes (bytes), elements (array/set/range), entries (map); throws otherwise |
| `type(x)` | Kind name (§2.1) |
| `str(x)` | String form (§2.6) |
| `num(x)` | Convert to number; throws on failure (§10.3) |
| `try_num(x)` | Convert to number; `nil` on failure |
| `bool(x)` | Truthiness (§2.4) |
| `args()` | CLI arguments as an array of strings |
| `exit([code])` | Exit the process; code must be a whole number 0–255 (anything else throws instead of silently exiting 0) |
| `sleep(seconds)` | Pause; a negative value throws (std/time's wrappers keep their documented no-op) |
| `now()` | **Milliseconds** since the epoch (std/time's `now_sec` divides by 1000 and returns true seconds, §14) |
| `platform()` | `"linux"` / `"macos"` / `"windows"`, by compile-time |
| `getenv(name)` | Environment variable, or `nil` if unset |
| `setenv(name, value)` | Set an environment variable |
| `cwd()` | Current working directory |
| `script_dir()` | Folder holding the main program (built app: folder holding the executable) — for assets beside the program |
| `chdir(path)` | Change working directory |
| `run(cmd)` | Run via shell; returns `%{status, stdout}` with stderr merged into stdout |

### 13.2 Files

| Signature | Behaviour |
|-----------|-----------|
| `read_file(path)` | Whole file as a string |
| `read_bytes(path)` / `write_bytes(path, data)` | Whole file as bytes / write bytes exactly (§2.3) |
| `write_file(path, text_or_bytes)` | Write (replace) a file |
| `append_file(path, text)` | Append to a file |
| `list_dir(path)` | Entry names, in unspecified order |
| `file_exists(path)` | Bool |
| `remove_file(path)` | Returns bool |

### 13.3 Math

One-argument functions `sqrt sin cos tan asin acos atan log log2 log10 exp
abs floor ceil round sign` take a number — plain, `bigint`, or `decimal`;
domain errors yield `nan`/`inf`, never throw. `abs`/`floor`/`ceil`/
`round`/`sign` stay exact (`abs(-1.5d)` is `1.5d`, `floor(19.99d)` is
`19d`); approximate functions convert exact kinds to double. Angles are
radians; `log` is natural. Exact numbers also work as indexes, slice
bounds/steps, range bounds/steps, repeat counts, match-pattern literals,
tensor shapes/elements, and timer/`substr`/`chunks`/`windows` sizes.

| Signature | Behaviour |
|-----------|-----------|
| `pow(a, b)` | `a ** b` |
| `atan2(y, x)` | Two-argument arctangent |
| `min(a, b, ...)` / `max(a, b, ...)` / `min(xs)` / `max(xs)` | Numbers (any kind, compared exactly, winning kind kept): two or more arguments, one argument, or one list of them — `max(3, 9, 4)` and `max([3, 9, 4])` are both 9. A `nan` anywhere propagates; `max([])` and `max()` throw (std/stats `max_of` returns `nil` for an empty list, and also orders text) |
| `gcd(a, b)` / `lcm(a, b)` | Whole numbers only — a fractional argument throws (`gcd(4.5, 1.5)` errors); whole exact kinds stay exact (`gcd(12n, 18n)` is `6n`) |
| `is_prime(n)` | Whole numbers only — `is_prime(2.5)` throws; accepts exact kinds; over 10^12 throws instead of hanging |
| `random()` | Uniform in [0, 1); seeded from OS entropy, no seed API; extra args throw |

### 13.4 Strings

All indexes/lengths are in characters (§2.3).

| Signature | Behaviour |
|-----------|-----------|
| `upper(s)` / `to_upper(s)`, `lower(s)` / `to_lower(s)` | Limited case mapping (§7.3) |
| `split(s, sep)` | Empty separator splits into characters; `split("", ",")` is `[""]` |
| `join(xs, sep)` | Elements stringified |
| `substr(s, start, len)` | Character-based, clamps; negative start counts from the end; start/length must be whole — a fraction throws |
| `find(s, sub)` | Character index of first match, or -1 |
| `index_of(s, sub)` / `index_of(xs, v)` | Character index, or array index by deep equality; -1 if absent |
| `contains(x, v)` | Array membership, substring, map key, set membership, range membership, or tensor element — agrees with `in` |
| `starts_with(s, prefix)` / `ends_with(s, suffix)` | Bool |
| `replace(s, from, to)` | Empty `from` is a no-op |
| `trim(s)` | Strip surrounding Unicode whitespace (White_Space, like regex `\s`; §7.3) |
| `chars(s)` | Array of one-character strings |
| `pad_left(s, width[, fill])` / `pad_right(s, width[, fill])` | Character width (must be whole — a fraction throws); only the fill's first character is used; fill must be non-empty text |
| `re_match(pattern, text)` | Linear-time regex **search** (not full match); bool. No pattern can hang: the engine is a Thompson NFA, not backtracking |
| `re_find(pattern, text)` | `%{text, start, end, groups}` or `nil` (character positions) |
| `re_groups(pattern, text)` | `[whole, g1, ...]` or `nil`; unmatched groups are `nil` |
| `re_find_all(pattern, text)` | All match strings |
| `re_split(pattern, text)` | Pieces split on matches |
| `re_replace(pattern, text, replacement)` | `$0`/`$&` whole match, `$1`..`$9` groups, `$$` literal |
| `bytes(...)` / `from_text(s)` / `to_text(data)` | Bytes construction and explicit text conversion (§2.3) |
| `bytes_hex(data)` / `bytes_from_hex(s)` / `bytes_base64(data)` / `bytes_from_base64(s)` | Hex/base64 for raw bytes, no UTF-8 rule |
| `base64_encode(s_or_bytes)` / `base64_decode(s)` | Base64 both ways; decode throws naming the bad character and answers text (use `bytes_from_base64` for raw bytes) |
| `hex_encode(s_or_bytes)` | Lowercase hex of the bytes |
| `chr(n)` / `ord(s)` | Code point <-> one-character string (UTF-8); `ord` on an invalid UTF-8 byte answers the byte value (§2.3) |
| `sha256(s_or_bytes)` / `hmac_sha256(key, msg)` / `pbkdf2_sha256(pw, salt, rounds)` | Hex digests (text or bytes); PBKDF2 for password storage |
| `random_bytes(n)` / `uuid()` | OS-random hex / version-4 UUID |
| `run_argv(argv[, input[, timeout_ms]])` | Subprocess without a shell: `%{status, stdout, stderr, timed_out}` |
| `http_request(method, url[, body[, headers[, timeout_ms]]])` | HTTP/HTTPS client (certificates verified via system OpenSSL): `%{status, headers, body, body_bytes}`; body may be text or bytes |
| `fs_stat(path)` / `make_dir(path[, parents])` / `rename_file(a, b)` / `copy_file(a, b)` | Filesystem depth; `fs_stat` is `nil` when missing |
| `utc_offset_min()` / `is_terminal()` | Local UTC offset minutes; stdout is a terminal |

Regex matches by Unicode code point; positions are character positions. Supported: literals,
`.`, `^`, `$`, classes, `\d\w\s` (and negations), groups `(...)`.
`\w`/`\W` are Unicode word characters (letters, marks, numbers, and
connector punctuation, so `café` and `中文abc` are words); `\d`/`\D`
are Unicode decimal digits (category Nd — Arabic-Indic `٠١٢٣`,
Devanagari, and fullwidth digits match, while other numbers such as
`²` and `½` do not), and `\s`/`\S` are Unicode whitespace (the
White_Space property — no-break space, em space, ideographic space,
and the line/paragraph separators match; zero-width space does not).
The same classes work inside `[...]`.
`(?:...)`, alternation, `* + ? {m,n}` with lazy forms. Backreferences
and lookaround are rejected with a clear error — they are what makes
backtracking engines hang.

### 13.5 Arrays and collections

| Signature | Behaviour |
|-----------|-----------|
| `push(xs, v)` | Mutates `xs`; returns `nil` |
| `pop(xs)` | Removes/returns last element; throws on empty |
| `keys(m)` / `values(m)` / `has(m, k)` | Map only; internal marker keys on sets/records/enums are hidden |
| `map_delete(m, k)` | Removes `k` from `m` in place; `true` if a key was removed, `false` if absent; throws on sets (use `set_remove`) and fixed-shape values (§7.2) |
| `sum(xs)` | Sum of numbers; `xs` may be an array or a flow (§6.7) |
| `map(xs, f)` / `filter(xs, f)` | New array; callback gets one argument; `xs` may be a flow |
| `reduce(xs, f, init)` | Callback gets accumulator and item; `xs` may be a flow |
| `any(xs, f)` / `all(xs, f)` | Bool; over a flow, pulls until decided, then closes it |
| `sorted(xs[, cmp])` | New array (`xs` may be a flow); numbers or strings only without `cmp`; `cmp` may return a number or bool; `nan` cannot be ordered and a `cmp` returning `nan` throws |
| `reverse(x)` | New array, or reversed string (by character) |
| `zip(a, b)` | Pairs, truncated to the shorter input |
| `enumerate(xs)` | `[[0, x], [1, y], ...]` |
| `flatten(xs)` | One level only |
| `unique(xs)` | Typed de-duplication; first occurrence wins |
| `concat(...)` | Concatenate arrays; non-array arguments are wrapped (`concat("a", "b")` is `["a", "b"]`) |
| `chunks(xs, n)` / `windows(xs, n)` | `n` must be a whole number > 0; fractional `n` throws |
| `partition(xs, f)` | `[matching, rest]` |
| `group_by(xs, f)` | Map keyed by typed label of the callback result (`"num:1"`, `"str:1"`, `"bool:true"`, `"nil:"`, `"bigint:…"`, `"decimal:…"`, like std/bag), so `1` and `"1"` never collide; a list/map/set/function key throws |
| `range(end)` / `range(start, end)` / `range(start, end, step)` | Range value, exclusive end (§7.5) |

### 13.6 Sets

| Signature | Behaviour |
|-----------|-----------|
| `set(...)` | Build a set from its arguments; a value containing `nan` throws (§7.4) |
| `set_has(s, v)` | Typed membership; `false` for `nan` |
| `set_add(s, v)` / `set_remove(s, v)` | Mutate in place and return the set; adding a value containing `nan` throws |
| `union(a, b)` / `set_union(a, b)` | New set |
| `intersect(a, b)` / `set_intersect(a, b)` | New set |
| `difference(a, b)` / `set_difference(a, b)` | New set |

### 13.7 JSON

| Signature | Behaviour |
|-----------|-----------|
| `json_stringify(v)` | JSON text; exactly one value — extra arguments throw (no pretty-print option) |
| `json_parse(s)` | Parse JSON; duplicate object keys throw, naming the key |

A set encodes as a JSON array of its members, a record as an object of its
fields (methods skipped), plain map keys are kept as-is. A
payload-less enum variant encodes as its name (`"ShapeE.Dot"`); an
enum value with a payload throws. Functions, ranges, `nan`, and
`inf` have no JSON form and throw instead
of silently becoming `null`; a cycle throws. `json_parse` rejects invalid
escapes and lone surrogates. Both directions reject nesting deeper than
200.

### 13.8 Introspection and limits

| Signature | Behaviour |
|-----------|-----------|
| `call_depth()` | Current user-function call depth: 0 at top level, 1 inside one user function; natives don't count, callbacks do |
| `set_max_depth(n)` | Set the recursion limit, clamped to 8..4000; `n` must be whole; returns the clamped value (§6.5) |
| `mem_usage()` | Resident memory in bytes (via /proc) |
| `cpu_time()` | Process CPU seconds |
| `stack_trace()` | Current call stack |

### 13.9 Art / canvas

See §11 for the model. `canvas(w, h)` (1..8192 each) creates the one global
canvas; `ground`/`paper`, `ink`/`paint`, `edge`, `edge_w`, `no_ink()`,
`no_edge()`, `gradient`, `gradient_h` set state; `dot`, `line`, `box`,
`circle` (diameter), `ellipse`, `tri`, `poly` draw; `noise(x[, y])` is
deterministic [0, 1); `art_pixel` / `art_get_pixel` access pixels;
`art_width()` / `art_height()` report size; `save_art(path)` writes BMP/PPM
by extension; `rgb(r, g, b)` / `rgba(r, g, b, a)` build colours (components
clamp).

### 13.10 Tensors and AI

A **tensor** is a value kind (`type(t)` is `"tensor"`, `t is tensor`):
a shape (list of dimension sizes; `[]` is a scalar tensor), contiguous
double data, and a device (`"cpu"` or `"gpu"`). `tensor([[1, 2], [3, 4]])`
builds one from nested rectangular number arrays (ragged or non-number
input throws); `tensor(5)` is scalar; `tensor([])` is empty (falsy,
`is empty`, `len` 0). Tensors compare by shape+values, work as set
members by value, print as `tensor([[1, 2], [3, 4]])`, and
`json_stringify` emits nested arrays. Indexing takes the first axis
(`t[0]` row, `t[1][0]` number, negative from the end, slices `t[0:2]`);
there is no `t[i, j]` form. Iteration and spread `[...t]` yield rows
(numbers for 1-D). Row assignment `t[0] <- tensor([9, 9])` mutates in
place — tensors alias like arrays/maps, so another name sees the edit.

Arithmetic `+ - * / **` and unary `-` broadcast (dimensions match or
are 1; scalars stretch); `@` / `matmul(a, b)` is matrix multiply,
including batched. Shape mismatches throw showing both shapes and a
fix. Constructors: `zeros`, `ones`, `full`, `eye`, `arange`,
`linspace`, `rand_tensor`, `randn` (seeded by `set_seed(n)`).
Shape tools: `shape`, `ndim`, `numel`, `reshape` (one `-1` infers),
`transpose`, `squeeze`, `unsqueeze`, `concat([a, b], axis)` (the
two-tensor form throws with guidance), `broadcast_to`, `flatten`,
`to_list`, `item` (scalar to number). Reductions: `sum`, `mean`,
`tensor_min`, `tensor_max`, `argmin`, `argmax` (optional axis).
Activations: `relu`, `sigmoid`, `tanh` (tensor form), `softmax`
(stable, last axis). `dot`/`outer` for vectors. Allocation is capped
(268M numbers) with a clean error instead of OOM.

**Devices.** `device(t)`, `to_device(t, "cpu"|"gpu")`, constructors
take a device name. `"gpu"` runs through an OpenCL backend loaded
dynamically at runtime (broadcast/unary/matmul/transpose/axis-sum
kernels; FP64 when the device exposes it, else FP32).
`gpu_available()` / `gpu_info()` report what answered. **Known
limit:** GPU execution is implemented but unverified — the
development machine has no GPU; with no OpenCL driver, requesting
`"gpu"` throws What happened / How to fix guidance and never
silently computes on CPU. Mixing devices in one operation throws.

**AI (`std/ai.vel`, 169 functions).** Reverse-mode autograd over
variables (`AI.variable` owns a copy of its numbers; `AI.constant`
never requires grad; `AI.backward(loss, keep_graph)` on a scalar
loss — a second backward on a consumed graph throws instead of
corrupting gradients; `AI.detach`/`AI.without_grad`/`AI.freeze`
stop gradients). Layers: linear/sequential/mlp (activation + init
choices), dropout, batch_norm (running stats checkpointed),
layer_norm, embedding, conv2d (stride/padding/dilation, im2col),
max_pool2d, flatten, multi-head attention, transformer_block,
tiny_gpt, rnn/gru, custom `AI.layer(params, forward)`;
train/eval mode with `AI.predict_model` (eval + no-grad + restore).
Losses: mse (shape-checked), cross_entropy (label smoothing, class
weights, ignore), binary_cross_entropy (stable, from logits), mae,
huber, l2_penalty. Optimizers sgd (momentum/nesterov/weight decay)
and adam (betas/eps/weight decay) read `opt.lr` live, so
`AI.lr_scheduler` (warmup/cosine/step/linear) and optimizer resume
actually work; `AI.clip_grad_norm`, `AI.early_stopper`,
`AI.check_finite` (nan/inf named, never silent), domain guards in
log/sqrt/exp. Own data: `load_csv`/`parse_csv` (quoted fields, CRLF,
BOM, categorical one-hot, median imputation counted, label/feature
selection by name or index), `load_json`/`load_jsonl`,
`dataset_from_records/lists/function`, `load_text` +
`text_dataset` (char/word) + `generate_text`, `bag_of_words`,
`load_pgm`/`load_ppm` (ASCII; binary/PNG/JPEG throw with guidance),
`fit/apply_standardizer` (train stats only), `transform_records`/`transform_csv`, recipe pipeline (`read_table`/`split_rows`/`fit_recipe`/`apply_recipe`, fit on train only), stratified/group/time splits, folds/cross_validate, data_loader, augmentation, describe_data.
Checkpoints: `AI.save`/`AI.load` `.vela-model` readable JSON with
architecture, bit-exact weights, metadata, optional optimizer
state, checksum; `load_weights` (shape mismatch throws, changes
nothing), `load_optimizer`, `checkpoint_info`, weights-only
`state_of`/`load_state` (strict or partial). Metrics:
classification precision/recall/F1, roc_auc, regression MAE/RMSE/R².
Gradients are verified against finite differences in
`audit-tests/scenarios_ai.vel` (136 checks); examples 82–93 train
XOR, moons, regression, digits, CSV flowers, text, a simulation
controller, a CNN, a tiny GPT, and the training ecosystem to
measured accuracy. Known limits: float64 tensors only (no
dtypes/views/mixed precision), distributed training are not
implemented; conv stride/padding/dilation, LSTM, and int8 quantized
export (`export_quantized`/`load_quantized`) are implemented; GPU
unverified (above).

### 13.11 Low-level natives behind std wrappers (internal)

These registered natives exist so std modules can be written in Vela.
They are **not** the stable public API — use the std wrapper named
beside each group; signatures may change with the wrapper.

| Natives | Public wrapper |
|---------|----------------|
| `gui_open gui_close gui_exists gui_widget gui_pack gui_click gui_get_text gui_set_text gui_get_value gui_set_value gui_canvas_clear gui_canvas_draw gui_canvas_text gui_after gui_mainloop gui_update gui_style` | `std/gui.vel` `window` |
| `sqlite_open sqlite_exec sqlite_close` | `std/sqlite.vel` `open`/`exec`/`query`/`close` |
| `spawn_task run_tasks task_done task_result yield_task chan_send chan_recv chan_len` | `std/task.vel` |
| `http_serve` | `std/web.vel` `site.serve` |
| `net_lookup net_listen net_accept net_connect net_send net_recv net_ready net_close net_port net_peer net_udp_open net_udp_send net_udp_recv ws_connect ws_send ws_recv ws_close` | `std/net.vel` |
| `profile_start profile_stop` | `--profile` flag |
| `read_key term_size write_out` | `std/term.vel` |
| `byte_len canonical_path fs_is_link fs_remove_tree` | `std/fs.vel` / `std/path.vel` helpers |
| `archive_zip archive_list archive_read archive_extract gzip_bytes gunzip_bytes` | `std/archive.vel` |
| `parallel_together` | `std/parallel.vel` |

## 14. Standard library (86 modules, 848 public functions)

Std modules are plain `.vel` files, **not auto-loaded**; import them by
path (§9), e.g. `import "std/list.vel" as L;` then `L.head(xs)`, or by
short name, `import "list" as L;`. Resolution (§9): beside the importing
file, then the working directory, then each `VELA_PATH` folder, then
beside the `vela` executable — so `std/` is found from any folder while
it sits next to the binary; no copying and no repo-root requirement. Each module file opens with a header that
is the detailed contract for its functions (arguments, returns, what
throws, what mutates); this section is the map, the headers are the
territory.

**Shared contract.** Bad input throws a message naming the function,
what it got, and how to fix the call — std never silently guesses:
wrong types are not quietly turned into text (`"42"`, `"nil"`),
negative/fractional counts and widths are not rounded or clamped into
a plausible-looking answer, and reversed bounds are not swapped.
The deliberate exceptions are documented per function: conversions
that answer `nil` (`convert.to_num`/`to_int`), lookups that answer
`nil` for "nothing there" (`list.head`/`last`, `find.find_first`,
`rand.pick`, `stack.pop_s`, `queue.front`, `counter.most_common`,
empty-input `stats` averages), and fallback parameters
(`list.head_or`/`last_or`, `find.find_first_or`, `map.get`,
`memo.get`, `env.get`, `result.unwrap_or`). Where `nil` is a real
stored value and would be ambiguous, the `_or`/`is_empty`/`has_key`
forms exist to tell "missing" from "stored nil".

**Mutation contract.** Most functions return new values and leave
their inputs untouched. The ones that change what you pass in say so
in their header and return the same value for chaining: `bag.add`,
`counter.inc`, `map.put`, `memo.set`/`get_or`, `queue.enqueue`,
`set.add`/`remove`, `stack.push_s`/`pop_s`. Note the asymmetry in
`queue`: `enqueue` mutates, but `take_front` does **not** — it
returns `[value, new_queue]` and you must keep the new queue.
Returned lists/maps share their nested items with the input (shallow
copies), so editing a nested list is visible through both.

**Internal helpers.** Top-level names starting with `_` are private
to their module: namespace, selective, and bare imports all skip
them (2026-12-23; before that, `_`-helpers such as `rand._trunc0`
leaked). The 848 exported names are exactly the public functions.

| Module | Exports (public) | Notes |
|--------|------------------|-------|
| `std/ai.vel` | abs_act accuracy adam add add_noise apply_minmax apply_recipe apply_standardizer attention_layer backward bag_of_words batch_norm batches best_threshold binary_cross_entropy blobs build_vocab check_finite checkpoint_info circles class_weights classification_metrics clip_act clip_grad_norm clip_grads clone concat_vars confusion constant conv2d cosine_schedule count_params cross_entropy cross_validate data_loader dataset_from_function dataset_from_lists dataset_from_records decode_ids describe_data detach div dropout early_stopper embedding embedding_lookup export_quantized encode_tokens eval_mode exp_act find_lr fit_minmax fit_recipe fit_standardizer flatten_layer flip_images folds forward_no_grad freeze gather_rows gelu gelu_layer generate_gpt generate_text grad gradcheck gru_layer he huber is_variable knn_predict l2_penalty layer layer_norm leaky_relu linear load load_csv load_json load_jsonl load_optimizer load_pgm load_ppm load_state load_text load_weights load_quantized log_act log_loss log_softmax lr_scheduler lstm_layer mae matmul max_pool2d mean_all mean_axis mlp moons mse mul neg oversample pad_sequences params_of parse_csv parse_csv_records permute power predict predict_model probabilities read_table regression_metrics relu relu_layer report reshape resume rnn_layer roc_auc sample save save_weights scaled_dot_product_attention sequential sgd sigmoid sigmoid_layer silu slice_axis slice_rows softmax split_by_group split_by_time split_data split_rows sqrt_act state_of std_axis stratified_split sub sum_all sum_axis summary tanh_act tanh_layer text_dataset tfidf tiny_gpt tokenize_words train train_batches train_mode train_model trainable_params transform_csv transform_records transformer_block transpose unfreeze value var_axis variable warmup_schedule where_var without_grad xavier zero_grad | Autograd + neural nets (§13.10). Variables are maps with `value`/`grad`; bad shapes/labels/loss inputs throw named errors |
| `std/tensor.vel` | `shape_text describe is_square diag trace normalize normalize_rows standardize cosine distance column one_hot all_close l2_norm` | Friendly tensor helpers; inputs never changed |
| `std/csv.vel` | `parse parse_rows stringify stringify_rows read read_rows write write_rows` | Quoted fields, CRLF, BOM; ragged rows throw naming the line |
| `std/date.vel` | `is_leap days_in_month from_epoch to_epoch now_parts today iso parse_iso format add_days add_months diff_days weekday day_of_year` | Civil-date math, UTC + explicit offset; invalid dates throw |
| `std/hash.vel` | `sha256 sha256_file hmac_sha256 pbkdf2_sha256 matches random_bytes token uuid` | Digests, constant-time compare, secure tokens |
| `std/url.vel` | `encode_component decode_component parse query_map query_text build` | URL parse/build and percent-encoding |
| `std/log.vel` | `set_level level set_sink to_file debug info warn error make` | Leveled timestamped logging |
| `std/cli.vel` | `parse help_text require` | Spec-driven argument parsing |
| `std/test.vel` | `it pending group run run_and_exit clear` | Test runner continuing past failures |
| `std/stream.vel` | `make from_list count_from cycle map filter take drop zip enumerate to_list each fold` | Lazy sequences pulled one at a time |
| `std/fs.vel` | `stat is_file is_dir exists make_dir rename copy read_lines write_lines walk remove_tree` | Filesystem depth; remove_tree refuses roots |
| `std/regex.vel` | `matches find groups find_all split replace escape` | Linear-time regex wrappers |
| `std/http.vel` | `request get post get_json post_json download` | HTTP/HTTPS client (certificates verified); download streams to disk with progress/resume/sha256 |
| `std/web.vel` | `escape fill reply json redirect not_found query form body_json title links text_of site` | Build websites: pages, JSON answers, static files, templates; site.serve(port) |
| `std/gui.vel` | `window` | Window apps: label/button/entry/checkbox/slider/canvas in Vela words (Tk underneath; needs display + Tk libs) |
| `std/term.vel` | `paint bold dim underline clear move_to hide_cursor show_cursor size bar spin table ask confirm choose key` | Terminal colour/bars/tables/questions; colour off when piped or NO_COLOR |
| `std/art.vel` | `pick_ink blob ring ngon star checker bar` | Drawing helpers on the global canvas (§11); canvas state they set stays set. `checker(cell, c0, c1)` draws exactly `ceil(w/cell)` × `ceil(h/cell)` squares (partial at the edges) and throws when `cell` is not positive — `cell` 0 used to loop forever. `star` points must be a whole number ≥ 2; fractional `ngon` sides throw |
| `std/bag.vel` | `empty add remove count_of to_list size` | Multiset; `add` mutates. Keys are typed: `1` and `"1"` are different items with different counts, and `to_list` returns items in their original kind (numbers stay numbers). Items must be text/number/bool/nil; amount must be a positive whole number |
| `std/check.vel` | `assert_true assert_false assert_eq assert_nil assert_near assert_throws assert_contains assert_not_eq` | Return `true` on pass, throw the message (a string) on failure. `assert_near(a, b, tolerance)` is for computed decimals; negative tolerance or non-numbers throw |
| `std/chunk.vel` | `of slide` | `of` = consecutive pieces, `slide` = overlapping windows; neither mutates. A size that is not a positive whole number **throws** (it used to quietly give `[]`) |
| `std/convert.vel` | `to_num to_str to_bool to_int` | `to_num`/`to_int` answer `nil` for no numeric meaning and never throw; `to_num(true)` is `1`, `to_num(false)` is `0`; `to_int` truncates toward zero and answers `nil` for inf/nan. `to_bool` accepts only recognized forms — `"true"/"1"/"yes"/"on"`, `"false"/"0"/"no"/"off"/""` (case/space-insensitive), bools, numbers (0 false, nan throws), `nil` false — and **throws** on anything else (`"maybe"`, `"2"`, `[]`) instead of calling it true |
| `std/counter.vel` | `empty inc get_count total most_common` | Text-keyed counting map; `inc` mutates (amount may be fractional/negative). `most_common` is `[key, count]`, `nil` when empty, ties broken by sorted key order. Non-number stored values throw |
| `std/encode.vel` | `to_hex from_hex hex_to_bytes to_json from_json to_base64 from_base64 base64_to_bytes escape_html unescape_html` | `from_hex` is the inverse of `to_hex` (UTF-8 bytes, two digits per byte); odd length, non-hex digits, and invalid UTF-8 throw with the position named. `to_json`/`from_json` are the `std/json` format under other names; validation failures throw messages naming the function |
| `std/env.vel` | `get set platform_name argv working_dir` | `get(name, fallback)` returns the fallback only when unset (set-to-`""` returns `""`); empty names and names containing `=` throw in both `get` and `set`. `set` stores `str(value)` for this process only; there is no unset |
| `std/find.vel` | `index_of includes find_first find_first_or` | Exact typed equality (`1` does not match `"1"`); `index_of` shadows the built-in inside the module. `find_first` answers `nil` on no match; `find_first_or(xs, pred, fallback)` when `nil` could be a real match |
| `std/fmt.vel` | `num_pad map_line bracket repeat_str` | `num_pad(-7, 5)` is `"-0007"` — sign-aware zero padding (other fills pad the sign as ordinary text). `repeat_str` throws on negative/fractional counts and builds by doubling. `map_line` rejects non-maps (a set no longer prints its internal markers) |
| `std/io.vel` | `read write append exists remove list` | `read` on a directory **throws** (the raw built-in silently returned `""`, like an empty file). Failed read/write/append/list throw naming the path; only `exists`/`remove` report failure as `false`. Parent directories are never created |
| `std/iter.vel` | `foreach filter_map fold enumerate_list` | Nothing mutates the input list. `filter_map` drops `nil` results, so `nil` can never be a kept value |
| `std/each.vel` | `keep map_by sum_by tally_by take_while flat_map scan` | Enumerable companions to `iter`; nothing mutates the input. `sum_by` answers must be numbers and `tally_by` keys text — both throw instead of guessing; `take_while` stops calling its predicate at the first rejection; `scan` keeps every accumulator step |
| `std/cache.vel` | `make has_key get put get_or size keys_lru clear` | Bounded LRU cache with text keys; `put`/`get`/`get_or`/`clear` mutate, a hit promotes, overflow evicts the least recently used key. Stored `nil` counts as present; capacity must be a whole number ≥ 1 |
| `std/json.vel` | `parse stringify stringify_pretty` | `stringify_pretty(v, indent := "  ")` is the indented form for files humans read; empty maps/lists stay `{}`/`[]`. All three validate and throw named errors: bad JSON, trailing junk, and values with no JSON form (function/range/enum/nan/inf/cycle) never become silent `null` |
| `std/list.vel` | `head head_or tail last last_or sum_list map_list filter_list uniq flat len_list is_empty take drop rev sorted_list chunks zip_lists` | Nothing mutates; returned lists are new (items shared). `head`/`last` answer `nil` when empty — `head_or`/`last_or` take a fallback. `take`/`drop` **throw** on negative or fractional counts. Own `chunks` implementation; shadows the built-in inside the module |
| `std/logic.vel` | `all_true any_true none_true if_then` | Truthiness per element; empty list: `all_true`/`none_true` true, `any_true` false. `if_then` arguments evaluate eagerly — it is not a conditional |
| `std/map.vel` | `get put remove key_list value_list size_map has_key merge map_values pick omit invert` | `put`/`remove` mutate; everything else returns new maps. See below |
| `std/math.vel` | `clamp abs_num sign minmax lerp in_range even odd round_to` | `clamp`/`in_range` **throw** on reversed bounds (`lo > hi`) instead of swapping or answering false; `even`/`odd` throw on fractional numbers. `round_to(x, places := 0)` rounds halves away from zero; negative/fractional `places` throws. `sign` shadows the built-in inside the module |
| `std/memo.vel` | `empty has_key get set get_or size` | Plain map cache; `set`/`get_or` mutate. A stored `nil` counts as present; if the compute function throws, nothing is cached. No size limit or eviction |
| `std/pair.vel` | `of first second swap` | A pair is a plain two-item list; `first`/`second`/`swap` throw on anything that is not exactly two items. `swap` returns a new pair |
| `std/path.vel` | `join2 basename dirname extension` | `/` separators only; no Windows separators, no `.`/`..` resolution. `join2` collapses repeated slashes to exactly one (`join2("a//", "/b")` is `"a/b"`; `b` never replaces `a`) and throws on non-strings; `dirname` likewise ignores trailing/repeated slashes (`dirname("a//b")` is `"a"`, `dirname("//a/b")` is `"/a"`) |
| `std/queue.vel` | `empty enqueue take_front front size is_empty` | FIFO held as a plain array. `enqueue` mutates and returns the same queue; `take_front` returns `[value, new_queue]` and does **not** mutate — keep the returned queue. Non-array input throws |
| `std/rand.vel` | `unit int_between pick chance shuffle` | No seed API: test bounds/membership, never exact values. `int_between(lo, hi)` is inclusive and **throws** on reversed or fractional bounds (no silent swap). `chance(p)` throws outside 0..1 (`chance(0)` always false, `chance(1)` always true); `shuffle` returns a new array, input unchanged; `pick([])` is `nil` |
| `std/range.vel` | `ints ints_by` | Inclusive at both ends, plain lists. An empty span is `[]`, but `ints_by` step 0 **throws**; fractional bounds/step throw |
| `std/result.vel` | `ok err is_ok is_err unwrap_or unwrap map_ok and_then` | Plain maps `%{ok: true, value: ...}` / `%{ok: false, error: ...}`, shape-validated by every reader: a forged or half-built result (`%{}`, `%{ok: true}` with no value) throws instead of being read as ok/err. `unwrap` throws the error message on `err`; `and_then` chains result-returning steps and throws if a step returns a non-result. Inside a function, `must` (§6.8) unwraps an ok result or returns the err from the enclosing function at once |
| `std/set.vel` | `new_set from_list to_list add remove has_item unite common without` | `add`/`remove` mutate in place and return the set; `unite`/`common`/`without` return new sets. Membership is typed (`1` ≠ `"1"`). `to_list` order is not promised — sort it yourself when order matters |
| `std/sort.vel` | `asc desc sorted_copy by_key by_key_desc` | Every function returns a new list; input never changes. Sorting is **stable**, including `desc`/`by_key_desc` — equal items/keys keep their original order (ties never flip). `by_key`/`by_key_desc` sort maps/records/pairs by a key function; keys must be all numbers or all text |
| `std/stack.vel` | `empty push_s pop_s peek size is_empty` | LIFO held as a plain array; `push_s`/`pop_s` mutate. `pop_s` on empty gives `nil`, unlike built-in `pop`. Non-array input throws |
| `std/stats.vel` | `mean min_of max_of sum_sq count median variance stdev mode` | Empty input: `mean`/`min_of`/`max_of`/`median`/`variance`/`stdev` give `nil`, `sum_sq`/`count` give 0. `median` averages the two middle values on an even count and does not reorder the input. `variance` is **population** variance (divide by n, not n−1); `stdev` is its square root. Non-array input and non-number elements throw |
| `std/str.vel` | `upper lower pad pad_end contains_str starts ends strip chars_of replace_all is_blank join_with` | Text arguments must be strings and throw otherwise (padding also accepts a number). Padding follows the exact-width pattern rule (below). `is_blank(nil)` is true on purpose; `is_blank(0)`/`is_blank(false)` throw |
| `std/table.vel` | `col where_eq nrows` | Array-of-maps rows; nothing mutates, result rows are the same maps. Missing key: `col` gives `nil`, `where_eq` never matches (not even `nil` — only an explicitly stored `nil` matches). Non-array rows, non-string keys, and non-map rows (including records) throw |
| `std/text.vel` | `lines words count_char repeat_text title_case pad_left pad_right` | `lines` strips the `\r` of CRLF endings (`"a\r\nb"` → `["a", "b"]`). `title_case` starts a word after whitespace **or a hyphen** (`"mary-jane watson"` → `"Mary-Jane Watson"`; apostrophes stay inside a word). `pad_left`/`pad_right` shadow the built-ins inside the module and follow the exact-width pattern rule (below); `repeat_text` requires a whole-number count ≥ 0 and builds by doubling |
| `std/time.vel` | `now_sec sleep_ms sleep_sec` | `now_sec()` returns **true seconds** since the epoch as a fractional number. (It used to return milliseconds by passing `now()` through; the built-in `now()` is still milliseconds — §13.1. Code that treated `now_sec()` as ms must switch to `now()`.) Negative sleeps are no-ops; non-numbers throw |
| `std/util.vel` | `identity default coalesce repeat_val` | Only `nil` counts as missing — `0`, `""`, and `false` are real values. `repeat_val` throws on negative/fractional counts; repeated maps/arrays are shared, not copied |

| `std/complex.vel` | `make re im add sub mul div neg conj abs_c magnitude arg from_polar exp_c log_c sqrt_c pow_c equals is_real is_imaginary parse to_string` | Complex numbers as `%{re, im}` maps; plain numbers accepted as real; division/log/arg of zero throw |
| `std/compress.vel` | `compress decompress is_compressed` | Pure-Vela LZ77+Huffman lossless text compression with checksum |
| `std/deque.vel` | `empty from_list push_front push_back pop_front pop_back peek_front peek_back get set size is_empty clear rotate to_list` | Double-ended queue |
| `std/fraction.vel` | `make numerator denominator add sub mul div neg reciprocal abs_f pow_f compare equals is_zero is_integer to_float to_num parse to_string` | Exact rational arithmetic, always normalized |
| `std/graph.vel` | `empty add_node add_edge add_undirected has_node nodes neighbors neighbours node_count edge_count weight bfs dfs reachable components has_cycle toposort dijkstra distances shortest_path` | Weighted graphs; negative Dijkstra edges throw |
| `std/heap.vel` | `make_heap make_min make_max from_list push_h pop_h peek_h peek_priority size is_empty clear drain to_list` | Binary-heap priority queue, stable ties |
| `std/ini.vel` | `parse stringify get get_num get_bool has_section has_key sections` | INI config with typed getters |
| `std/rng.vel` | `make_rng from_state` | Seeded reproducible RNG objects with state save/restore |
| `std/semver.vel` | `parse to_string is_valid compare equals satisfies bump max_version min_version sort_versions` | Semantic versions and `^`/`~`/`>=` constraints |
| `std/sqlite.vel` | `open exec query close` | Real SQLite via system libsqlite3; `?` parameters bind from an array |
| `std/store.vel` | `open get put has delete keys all size flush close clear path` | Embedded key/value document store in one JSON file |
| `std/task.vel` | `spawn run done result yield channel send recv pending` | Cooperative tasks + bounded channels; one task runs at a time |
| `std/net.vel` | `lookup listen accept connect send send_line recv recv_line ready close port peer udp_open udp_send udp_recv websocket ws_send ws_send_binary ws_recv serve` | TCP client/server, UDP, DNS lookup, websocket client (`ws://`/`wss://`, certificate verified, fragments joined, pings answered); explicit millisecond timeouts, `nil` for clean close / nobody-there, throws on timeout |
| `std/supervise.vel` | `child run run_guarded watch` | Restart failing work with doubling backoff and `max_restarts`; `watch` runs children as tasks, `one_for_one` (default) or `one_for_all` |
| `std/money.vel` | `of zero amount currency add sub times compare is_money is_zero round format` | Exact decimal money; mixing currencies throws |
| `std/duration.vel` | `parse format add sub times compare seconds minutes hours days weeks total_seconds total_minutes total_hours` | Durations like `1h30m` |
| `std/validate.vel` | `email phone url card` | Shape checks returning `%{ok, reason}` (not proof of existence) |
| `std/geo.vel` | `distance_km bearing geohash ungeohash` | Haversine distance, bearing, geohash |
| `std/template.vel` | `render names` | `{{name}}` templates, optional HTML escape, `{{{name}}}` raw |
| `std/diff.vel` | `lines show apply` | Line diff with checked apply |
| `std/glob.vel` | `matches find` | `*`/`?`/`**` pattern matching and file search |
| `std/unicode.vel` | `graphemes count width normalize reverse` | Grapheme clusters (common cases), terminal width, Latin normalize |
| `std/archive.vel` | `create create_bytes list list_bytes read_entry extract gzip gunzip gzip_file gunzip_file` | ZIP create/list/read/extract + gzip; traversal-safe (absolute/`..`/backslash/duplicate/link entries refused whole, no write-through-symlink, decode-before-write, no overwrite by default); reads deflate ZIPs/gzip from other tools, writes deterministic stored ZIP/gzip; ≤10000 entries, ≤512 MiB expanded, no zip64/encryption |
| `std/frame.vel` | `from_rows from_columns columns shape rows column head tail select drop rename filter sort_by add_column describe group_count group_sum inner_join to_csv` | Dataframe as `%{columns, data}`; validated shape, nothing mutates, nil = missing (describe skips, sort nils last, join nil never matches) |
| `std/chart.vel` | `bar line scatter pie histogram save` | Standalone SVG text; labels/titles XML-escaped, negative values with zero baseline, options title/width/height/color (unknown options throw) |
| `std/yaml.vel` | `parse stringify` | YAML subset: nested maps/lists, list-of-maps, flow values, quoted/plain scalars, comments; duplicate keys throw; anchors/tags/block scalars/multi-doc throw naming the line; round-trips |
| `std/toml.vel` | `parse stringify` | TOML subset: tables, arrays of tables, dotted/quoted keys, strings/ints (0x/0o/0b)/floats/bools/arrays/inline tables, dates kept as text; duplicates/redefined tables throw; multi-line strings throw; round-trips (nil throws) |
| `std/parallel.vel` | `together map` | Jobs in forked isolated worker processes (1–32 workers, optional per-job timeout); results and captured stdout in input order, lowest-index failure thrown; only plain data crosses back |
| `std/wav.vel` | `make parse to_bytes read write frames duration info tone silence gain normalize peak rms mix concat slice reverse mono channel` | WAV audio as `%{rate, channels, samples, bits}` (samples -1..1 interleaved); reads integer PCM 8/16/24/32-bit and 32-bit float incl. WAVE_FORMAT_EXTENSIBLE, writes 8/16/24-bit PCM; `tone` synthesizes sine/square/triangle/saw; transforms return new values, compressed/truncated files throw |
| `std/image.vel` | `make from_rows to_rows get set grayscale invert flip_h flip_v rotate90 crop resize brightness contrast threshold blur histogram average_color to_ppm to_pgm to_bmp parse read write` | Raster images as `%{width, height, pixels}` ([r,g,b] 0..255 row-major); PPM P6/P3, PGM P5/P2 (maxval to 65535 scaled) and uncompressed 24/32-bit BMP read, written by extension; `set` mutates, transforms return new images; paletted/compressed BMP and truncated files throw |
| `std/cron.vel` | `parse is_valid matches next_after next_n describe` | Cron expressions (5 fields or @daily-style nicknames; lists, ranges, steps, JAN/MON names) in UTC epoch seconds; classic dom/dow either-matches rule; `next_after` searches five years then throws on impossible dates |
| `std/i18n.vel` | `locales language_of direction plural_category format_number format_percent ordinal list_format catalog has_translation translate` | Locales for 24 languages (regional tags fall back to language, unsupported throws): CLDR plural categories, locale number/percent formats (incl. Arabic-Indic digits, Indian grouping), ordinals, list joining, and message catalogs with plural forms, {name} interpolation and en fallback |
| `std/markdown.vel` | `parse to_html to_text headings links slug escape_html inline_html` | Markdown subset to HTML/plain text/outline/links: ATX+setext headings with deduplicated slug ids, emphasis/strike/code spans, fenced code, links/images/autolinks, nested blockquotes, bullet/ordered/task lists, aligned tables, rules, hard breaks. Raw HTML is escaped, never passed through, and `javascript:`/`data:`/`vbscript:`/`file:` addresses render as text only; reference links/footnotes/HTML blocks read as ordinary text |
| `std/docs.vel` | `parse_module module_page index_page spec_page generate` | Documentation site generator: parses std module headers and public signatures into static HTML (index + one page per module), renders SPEC Markdown through std/markdown; line-based parsing in the shape std modules are written, private `_` names never documented. Tool shell: `projects/docs-site/main.vel` |
| `std/coverage.vel` | `executable_lines measure report` | Line coverage: runs a program once under the interpreter debugger with a breakpoint per executable line and reports covered/uncovered lines with hit counts. Main file only (the debugger's limit); stdin-reading programs misreport; executable lines recognised by shape. Tool shell: `projects/coverage/main.vel` |

**The exact-width padding rule** (shared by `text.pad_left`/
`text.pad_right`, `str.pad`/`str.pad_end`, and `fmt.num_pad`): a fill
longer than one character repeats as a pattern and is cut to exactly
the missing width, so a padded result is always exactly `width`
characters when padding was needed — `pad_left("7", 5, "ab")` is
`"abab7"`, never an overshoot. An empty or `nil` fill, and a
negative, fractional, or non-number width, throw. (The built-in
`pad_left`/`pad_right` differ only in fill handling: they keep
only the fill's first character; fractional widths throw there
too, §13.4.)

`std/map.vel` helpers in detail:

- `remove(m, key)` — delete `key` in place, `true`/`false` for
  removed/absent (the `map_delete` built-in, §7.2).
- `merge(a, b)` — new map, `b` wins on shared keys, inputs unchanged.
- `map_values(m, f)` — new map, `f` applied to every value.
- `pick(m, wanted)` / `omit(m, unwanted)` — new map with only / without
  the given keys.
- `invert(m)` — keys and values swapped; values become text keys
  (`1` becomes `"1"`, `true` becomes `"true"`). It **throws** when two
  values would land on the same key — including `1` and `"1"` — and on
  values with no honest text key (`nil`, lists, maps, sets,
  functions), so inverting never silently drops an entry.

### Round 4 additions (2026-12-23)

- **Decimal**: `12.30d` literal / `decimal("19.99")`; exact
  coefficient+scale, scale preserved in printing, `decimal_round`
  half-even, division half-even to 12 places past operand scale;
  negative whole powers are reciprocals, exact whenever the
  reciprocal terminates at whatever scale it needs (`2d ** -2` is
  `0.25`, `2d ** -50` writes out all 50 places — never a silent
  `0`); a non-terminating reciprocal (`3d ** -50`) is divided with
  enough places for 12 significant digits however small it is, and
  a power needing over a million places errors plainly.
  Mixing with plain numbers converts the number by its printed form;
  mixing with bigint is exact. `type(x)` is `"decimal"`.
- **Debugger**: `vela debug file.vel --break N` (repeatable);
  commands `break/step/next/continue/locals/print/stack/quit`;
  main file only.
- **Event loop**: `after(ms, fn)`, `every(ms, fn)`,
  `cancel_timer(id)`, `run_loop()`, `loop_stop()`. Cooperative:
  callbacks run one at a time on the calling thread.
- **Registry**: `VELA_REGISTRY` folder with `index.txt`
  (`name version source [dep@constraint,...]`);
  `vela pkg search`, `vela pkg add name@^1.0.0` solves `^`/`~`/
  `>=`/`<=`/`>`/`<`/exact constraints over the dependency closure,
  highest satisfying version wins, conflicts are errors. Package
  names are validated as single path components everywhere (typed,
  registry index, dependencies, `vela.lock`); plain `http://`
  sources are refused beyond loopback, archive downloads are
  https-only (loopback http excepted) and their
  SHA-256 is recorded in `vela.lock`, and a `./registry` folder in
  the project is never picked up automatically.
  `vela pkg publish [registry-dir]` packs the project's
  `.vel`/`.toml`/`.md`/`.txt`/`LICENSE` files (never `packages/`,
  `.git`, or symlinks) into a deterministic
  `artifacts/<name>-<version>.zip`, appends
  `name version artifact deps sha256:...` to `index.txt`, and
  refuses to replace a published name+version with different bytes
  (identical republish is a no-op). Installing such an artifact
  verifies the recorded hash and extracts with the traversal-safe
  archive reader. `vela pkg audit [registry-dir]` re-checks index
  names/versions/duplicates, artifact hashes, zip safety, the
  `vela.toml` inside each zip, and this project's `vela.lock`
  against `packages/`; any problem exits 1. The artifact path in
  `index.txt` is registry-relative (`artifacts/<name>-<version>.zip`),
  so a registry works from any working directory. Every add form —
  local path, registry constraint, git/archive URL — installs into
  `packages/<name>`, records the direct dependency in `vela.toml`
  `[dependencies]`, and records the exact source in `vela.lock`
  (local installs record a hash of the installed tree), so
  `import "<name>"` (entry point `<name>.vel`, else `main.vel`),
  `pkg list`, `pkg update`, `pkg remove` and `pkg audit` all see the
  same package; audit fails if a file under `packages/` was modified
  after install.
- **Hosted registry client**: `VELA_REGISTRY` may instead be an
  `https://host[/path]` base address (plain `http://` only for
  `127.0.0.1`/`localhost`, for local development), and
  `vela pkg publish https://host/path` uploads there. The protocol
  serves the same bytes as a local registry folder:
  `GET <base>/index.txt` (the same index lines; artifact sources
  are registry-relative `artifacts/<name>-<version>.zip` or absolute
  https URLs, and a relative source may not climb out of the base
  with `..`), `GET <base>/artifacts/<name>-<version>.zip`,
  `PUT <base>/artifacts/<name>-<version>.zip` (the deterministic
  zip, with an `X-Vela-Sha256: sha256:...` header), then
  `POST <base>/publish` with one index line as `text/plain`.
  Publishing sends `VELA_REGISTRY_TOKEN`, when set, as an
  `Authorization: Bearer` token on the two publish requests only —
  never on index/artifact reads. A conforming server must refuse
  (`409`) to overwrite a published artifact or index entry with
  different bytes, verify the uploaded artifact's hash before
  recording its index line, and treat an identical republish as
  idempotent (`200`); the client uploads the artifact before
  recording the index line, so an interrupted publish leaves at
  most an unindexed artifact and retrying finishes it. Installing
  from a hosted registry requires the `sha256:` field in the index
  (a missing hash is refused, never installed unverified), verifies
  it after download and **before** creating `packages/<name>` — a
  corrupted artifact installs and records nothing — and refuses
  hosted entries that are not `.zip` artifacts. `vela pkg search`,
  `add name@constraint` (including the dependency closure) and
  `audit` all work against the hosted index/artifacts; audit
  re-downloads and hash-checks them. Redirects are not followed (a
  registry answers directly), certificates are verified, and the
  transport is `curl`, as for https archive downloads. **No central
  Vela registry exists** and none is faked: the base address is a
  server the user runs or trusts. A reference server written in
  Vela itself ships in `projects/registry-server/` (storage core
  plus a `std/web` shell; `GET /audit` re-hashes every indexed
  artifact), proved against the real client in
  `audit-tests/scenarios_registry_docs_coverage.vel`, and the
  client protocol is also proved in
  `audit-tests/scenarios_round6_e.vel` against a local test server
  on `127.0.0.1` (publish/install round-trip in fresh folders,
  wrong-token and conflicting publishes refused, corrupted artifact
  refused by hash).


## 14A. Expansion wave 1 (comprehensions, defaults, literals, everyday std)

**Comprehensions** use Vela's own words — value first, then clauses:

```vela
users := [%{id: "ada", tags: ["math"]}, %{id: "alan", tags: ["code"]}];
squares := [x * x repeat x in 1 through 10 when x % 2 == 0];
by_id   := %{u.id: u repeat u in users};
tags    := #{t repeat u in users repeat t in u.tags};
```

Clauses nest left to right; each `repeat name in source` may carry a
`when guard`. Sources iterate exactly like `repeat` (list, range,
string characters, set members, map `[key, value]` pairs, tensor
rows); anything else throws. Map keys must be strings; duplicate
keys are last-wins, like a map literal. A range source over ten
million values throws instead of exhausting memory.

**Record defaults and spread.** `record User { name: str, role: str := "member" }`
fills omitted fields from the default, evaluated fresh at each
construction in the declaring scope and type-checked like a given
field. `new User{...ada, role: "admin"}` copies ada's fields, then
explicit fields override; ada is unchanged (the copy is shallow).
Spreading a different record type, or a map with undeclared fields,
throws. Shorthand `new Point{x, y}` and `%{x, y}` take values from
scope names of the same name.

**Literals.** `raw"C:\path"` is a string with literal backslashes —
no escapes, no interpolation: `raw"${x}"` is the four characters
`${x}`, even when `x` is undefined. `0xFF` and `0b1010` are hex and
binary numbers (underscores may separate digits: `0xFF_FF`,
`1_000_000`, `1_000.5`); a trailing `n` makes them exact bigints
(`0x10n`). A bad digit in a hex/binary literal is a parse error.

**Short std imports.** `import "money" as Money;` finds
`std/money.vel` beside the program, in the working directory, or
beside the executable. Path imports keep working unchanged.

**Everyday std modules** (86 modules, 848 public functions):
`money` (exact decimal amount + currency; mixing currencies
throws, plain fractional amounts are refused), `duration`
(`parse("1h30m")`, arithmetic, `format`), `validate`
(email/phone/url/card returning `%{ok, reason}`), `geo`
(haversine distance, bearing, geohash), `template`
(`{{name}}` render with optional HTML escaping, `{{{name}}}` raw,
missing names throw), `diff` (line diff, `show`, checked `apply`),
`glob` (`*`, `?`, `**` matching and `find`), and `unicode`
(grapheme clusters for combining marks, variation selectors, skin
tones, ZWJ sequences and flag pairs; terminal `width`; Latin
accent `normalize` — honestly not full Unicode segmentation/NFC).

## 15. Limits and known defects

Normative limits first, then current defects. A defect listed here is a
bug against this SPEC's own contract ("where implementation and SPEC
disagree, that is a bug in one of them"), documented so nobody builds on
the broken behaviour.

| Limit | Value / behaviour |
|-------|-------------------|
| Call depth | 2000 user-function frames by default; `set_max_depth(n)` sets it, clamped to 8..4000, `n` must be whole; `call_depth()` is 0 at top level; natives don't count, callbacks do; exceeding it is a catchable runtime error (§6.5) |
| Web server (`http_serve`) | Header block ≤ 64 KiB (431 past it), request body ≤ 16 MiB (413), one 10 s deadline per request (408), at most 128 concurrent clients, `Connection: close` on every response; chunked request bodies are refused with 501 |
| Parser nesting | Extremely deep nesting (thousands of parentheses/brackets/blocks) is a clean parse error ("code is nested too deeply"), never a crash; exact thresholds are implementation detail |
| Value nesting | Printing and `==`/`!=` are iterative with no depth limit (100000-deep values work; cyclic values print with `[...]` / `%{...}` and compare by shape) |
| JSON depth | `json_stringify`/`json_parse` reject nesting deeper than 200 (this is also how cycles surface). Depth is the only bound: a shared sub-value is written out in full at every place it appears, so output size follows the expanded value, not the number of distinct objects |
| Numbers | Plain numbers are IEEE-754 doubles; `123n` bigint and `12.30d` decimal are exact at any size (§2.2) |
| Bitwise | Whole numbers in signed 64-bit range; shifts 0..62; `<<` rejects negative base and overflow; `>>` arithmetic (§4.2) |
| Strings | UTF-8 by code point for `len`/index/slice/`chars`/`substr`/`reverse`/iteration; invalid bytes are single characters (`ord` answers the byte, case mapping preserves them); indexing/`substr`/slice are O(1) per character on large strings after a one-time lazy offset scan; identifiers ASCII only; case mapping one-to-one, limited to ASCII/Latin-1/Greek/Cyrillic (§7.3); `trim` strips Unicode White_Space |
| Canvas | 1..8192 per side, one global canvas, BMP/PPM export (§11) |
| Regex | Linear-time Thompson NFA (no backtracking hang), Unicode code points and `\d`/`\w`/`\s` classes, character positions; no backreferences/lookaround |
| Random | `random()` in [0, 1), seeded from OS entropy, no seed API |
| Time | Built-in `now()` is milliseconds since the epoch; std/time `now_sec()` is true seconds; `cpu_time()` is process seconds |
| Memory | No language-level limit; `mem_usage()` reports RSS |
| Platform | `platform()` is compile-time; `run()` needs a POSIX shell; paths use `/` |
| Determinism | Map/set iteration and printing order is sorted internal key order; `list_dir` order is unspecified |
| Bytes | Immutable raw byte sequence (§2.3); no JSON form; index assignment throws |
| Networking | `std/net.vel` sockets are blocking with explicit millisecond timeouts (0 = wait forever, except `ready` where 0 peeks); one `recv` is one stream chunk, not a message (`recv_line` for line protocols); websocket messages are capped at 16 MB; `wss://` needs system OpenSSL and verifies chain + hostname; a blocked task blocks cooperative siblings, so poll with `ready` when juggling sockets |
| Effects | `touches` tracks only `files` and `net`; undeclared functions are unchecked; the static check sees what is resolvable at definition time and the runtime backstop refuses the rest when it actually runs (§6.6) |
| Supervision | `std/supervise.vel` counts restarts over the whole run (no time window) and cannot interrupt a hung worker — give network work its own timeouts |
| Borrow (FFI) | Explicit signatures only, at most 8 named parameters (64 eightbytes with shapes), no pointer values or out-parameters beyond `arr<...>` copy-back; variadic tails, shapes over 16 bytes and over-8-slot signatures are x86-64 only, Windows borrow needs the 64-bit MinGW build (§9.1) |

Known defects in the current implementation:

| Defect | Current behaviour |
|--------|-------------------|
| Forged marker shapes | Not forgeable: markers carry unforgeable tokens, so a hand-written or JSON-parsed `%{__set: true}` stays a plain map (§8.2). Avoid `__`-prefixed keys anyway — they are reserved |
| Module error lines | Module load errors name the module and line; module-function errors show the call-site line plus the module file/line in the message, but the source snippet shown is still the main file's (§9, §10.2) |
| Duplicate declarations | Redeclaring a function/record/enum/trait in the same scope replaces it (the REPL relies on this); duplicate fields/variants/methods inside one declaration throw. A declaration cannot overwrite a `:=`/`<-` variable in the same scope — that errors. After a record is redeclared, old instances fail `is` against the new shape (§8.1) |
| Fractional arguments | One rule (§13): whole-number arguments throw on fractions everywhere — indexing, slices, `chunks`/`windows`, `pad_*`, `gcd`/`lcm`/`is_prime`, `substr`, axes, `set_seed`, `set_max_depth`. Art coordinates rasterize (§11) |
