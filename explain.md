# Vela — Why It Works This Way

This document is Vela's **design rationale and mental model**: the ideas
behind the syntax, and how to predict what a program will do. It is not a
second reference manual.

- To **learn** the language step by step, use **[TUTORIAL.md](TUTORIAL.md)**.
- For the **normative rules** — what must happen, including edge cases —
  use **[SPEC.md](SPEC.md)**. Where this document and SPEC disagree, SPEC
  wins, and the disagreement is a bug in one of them.
- For **runnable programs** covering each feature, use
  [`examples/`](examples/).

> **Snippets are independent.** Each `vela` block below is a complete,
> standalone program. They are not meant to be pasted together into one
> file: several declare their own `record Point` or reuse a name like
> `double`, so if you combine blocks, keep only one declaration of each
> name.

---

## The mental model in one page

Vela is an **interpreted, dynamically typed** language with its own syntax.
You run programs with `./vela file.vel` or the REPL; there is no
compile-to-binary step. Source is tokenized, parsed into a tree, and
evaluated by walking that tree, top to bottom.

Five ideas predict most of Vela's behavior:

1. **Evaluation is eager and sequential.** Expressions produce values when
   reached, statements run in order, and an uncaught error stops the
   program. There is no hidden lazy or parallel evaluation to reason about.
2. **Names declare their intent.** `:=` creates a name once; `<-` creates
   or updates a name that is allowed to change. Mutation is visible at the
   declaration, not discovered later.
3. **Words carry the control flow, symbols carry the plumbing.** Conditions
   and loops read as English (`when`, `unless`, `until`, `repeat … through`);
   the few symbols (`:=`, `<-`, `==>`, `->`, `|>`) mark binding, definition,
   return, and data flow.
4. **Flexible data by default, fixed shape when you ask for it.** Maps,
   arrays, and sets are loose; records, enums, and traits are checked.
   Choosing a record is choosing to be told when the shape is wrong.
5. **No silent wrong answers.** When Vela cannot do what the code plainly
   asks — a missing record field, a fractional bitwise operand, an unknown
   escape, a value with no JSON form — it raises an error that says what
   happened and how to fix it, instead of guessing and continuing with a
   plausible-looking wrong result.

Optional type annotations (`x: num`, `f(n: num) : num ==> …`) fit this
model: they are runtime checks and documentation, not a separate compile
phase. Values carry their kinds at runtime, and annotations are verified
when the value flows through.

```vela
print("Hello, Vela");
x := 1 + 2 * 3;
print(x);   // 7
```

---

## Why `:=` versus `<-`

Most languages make you declare a variable once and then infer from later
code whether it ever changes. Vela asks you to say so up front:

| Form | Meaning | Can change later? |
|------|---------|-------------------|
| `name := value` | Create a fixed name | No |
| `name <- value` | Create a mutable name, or update it | Yes |
| `name += 1` | Compound update | Only if mutable |

**Rule of thumb:** if it will change, use `<-` from the first line. Use
`:=` only for names that are fixed for their whole life. Then a reader —
including you, later — can trust every `:=` name without searching the
file for assignments, and the interpreter enforces that trust: assigning
to a `:=` name, or re-creating an existing name with `:=`, is a runtime
error with an explanation, not a silent overwrite.

```vela
pi := 3.14159;
counter <- 0;
counter <- counter + 1;
counter += 1;
print(pi, counter);
```

Scopes nest, and functions are **lexical closures**: a function sees the
environment where it was created, including later updates to mutable
cells it captured. That is what makes the counter pattern work — `n` is
one mutable cell, shared by every call of the returned function:

```vela
make_counter() ==> {
    n <- 0;
    -> () ==> {
        n <- n + 1;
        -> n;
    };
};
c := make_counter();
print(c());   // 1
print(c());   // 2
```

Returns are explicit too: `-> value;` leaves the innermost function.
A one-expression body needs no return marker — `square(n) ==> n * n;`
returns the expression — but a block body returns only through `->`, so
control flow inside a block never falls off the end by accident.

Full rules: TUTORIAL Part A (names) and Part C (functions); SPEC §3–§4.

---

## Words over symbols

Vela's control flow is meant to be read aloud:

- `when cond { … } else when … { … } else { … }` — the condition is
  mandatory and sits before the block; there is no truthiness puzzle
  hidden in a bare block.
- `unless cond { … }` and `until cond { … }` say the negative directly,
  instead of forcing `when not …` everywhere.
- `repeat i from 0 to 5 { … }` excludes the end;
  `repeat i from 0 through 10 by 2 { … }` includes it. The difference
  between `to` and `through` is the whole point of having both words.
- `repeat item in xs { … }`, `repeat [k, v] in map { … }`, and
  `repeat 3 times { … }` cover collections, maps, and counted repetition
  without a general-purpose loop header to decode.
- `stop`/`bail` leave a loop; `next`/`skip` jump to the next turn.
  `and`/`or`/`not` and `&&`/`||`/`!` mean the same thing — pick the
  spelling that reads best. `say` is `print`, `ask` is `readline`.

```vela
sign(n) ==> {
    when n > 0 { -> "positive"; }
    else when n < 0 { -> "negative"; }
    else { -> "zero"; }
};
print(sign(-3));

total <- 0;
repeat i from 1 through 4 { total <- total + i; }
print(total);   // 10
```

One honest wart: `for` is a reserved word, but it is **not** a loop — it
exists only for `impl Trait for Type`. Iteration is always `repeat`.
Because keywords are reserved, words like `from`, `to`, `by`, `new`, and
`in` cannot be used as variable or parameter names.

The symbol operators are the conventional ones (`+ - * / % **`,
comparisons, `x in xs`, `x is empty`, bitwise `& | ^ ~ << >>`, ternary
`cond ? a : b`, nil-coalescing `??`, optional chaining `?.`). Division or
modulo by zero is a runtime error, never an infinity you didn't ask for.
The full operator tour is TUTORIAL Part A7 and
`examples/22_operators.vel`; this document does not duplicate it.

---

## Pipe flow: data reads left to right

Nested calls read inside-out; pipelines should read in the order the data
moves. The pipe does exactly one thing, with no special cases:

- `x |> f` calls `f(x)`.
- `x |> f(y)` calls `f(x, y)` — the piped value becomes the **first**
  argument, ahead of the arguments you wrote.

```vela
double(n) ==> n * 2;
inc(n) ==> n + 1;
print(5 |> double);            // 10
print(5 |> double |> inc);     // 11
```

Because the rule is purely mechanical, any function can be a pipe stage,
including lambdas and builtins, and a pipeline is just a call chain you
can rewrite by hand. Functions support the other conveniences you'd
expect around this style: trailing defaults (`greeting := "Hello"`,
evaluated at call time when the argument is omitted), named arguments
(`greet(who := "Ada")`), and lambdas (`(x) ==> x * 2`) for passing
behavior to `map`, `filter`, and friends. See TUTORIAL Part C and
`examples/03_functions.vel`, `examples/04_lambdas_pipe.vel`.

**Multiple results** are tuples, destructured at the call site — a fixed
sequence, distinct from an array you might grow:

```vela
pair() ==> (1, 2);
[a, b] := pair();
print(a, b);   // 1 2
```

Tuples are `(a, b, …)` literals (at least one comma, or empty `()`);
they index and destructure like the example in
`examples/29_tuples.vel` and `examples/33_multi_return.vel`.

---

## Flexible data, fixed shapes

Vela's value kinds are: nil, number, string, boolean, array, map, set,
range, tuple, function (user or native), record instance, and enum
variant. The interesting design choice is not the list — it is **where
looseness ends**.

**Maps are flexible.** `%{name: "Ada"}` is string-keyed data; reading a
missing key gives `nil`, which is what makes `??` and `?.` useful:

```vela
user := %{name: "Ada"};
print(user.name);
print(user.address?.city);        // nil
print(%{}.missing ?? "n/a");      // n/a
```

**Records are fixed.** Declaring a record is a promise about shape, and
Vela checks it: missing, unknown, duplicate, or wrongly-typed fields at
construction are errors; assigning a field checks its declared type;
reading a field the record does not have is an error that lists the real
fields; and fields are dot-access only (`p["x"]` is an error, so index
assignment cannot bypass the checks). The map-versus-record asymmetry —
missing map key → `nil`, missing record field → error — is deliberate:
a map is data you are exploring, a record is data whose shape you have
already decided.

```vela
record Point { x: num, y: num, }
p := new Point{x: 3, y: 4};
print(p.x, p.y);
print(p is Point);   // true
```

**Enums are fixed too.** A variant either carries exactly its declared
payload or is a plain named case; accessing an undeclared variant is an
error, and enum values cannot gain fields. You work with them through
`match` and `is`, not through their representation:

```vela
enum Shape { Circle(r), Rect(w, h), Point }

area(s) ==> match s {
    Shape.Circle(r) => PI * r * r,
    Shape.Rect(w, h) => w * h,
    Shape.Point => 0,
    _ => -1,
};
print(area(Shape.Rect(3, 4)));   // 12
print(Shape.Point is Shape);     // true
```

**Sets have typed membership.** `#{1, 2, 3}` holds unique members, and
`1` and `"1"` (likewise `nil`/`"nil"`, `true`/`"true"`) are different
members — membership never depends on how a value happens to print.
Change a set with `set_add`/`set_remove`; sets cannot gain fields.

**Methods** come in two flavors, both built on `self`. Record and `impl`
methods receive the instance as `self` automatically. Separately, any
function whose first parameter is named `self` can be called in method
style, `obj.method(args)`, passing `obj` as `self` — which is how a plain
map can carry behavior. **Traits** state a contract:
`impl Show for Point { … }` is checked to provide every method the trait
declares, while `impl Point { … }` simply adds inherent methods. See
`examples/28_record_methods.vel` and `examples/31_traits_impl.vel`.

**Strings are UTF-8 text, counted in characters, not bytes** — `len`,
indexing, slices, `chars`, `substr`, `reverse`, and `repeat c in s` all
agree on that. Interpolation is `"${expr}"`. Escapes are `\n \t \r \b \f
\\ \" \0` and `\uXXXX`; any other escape (such as `\d` — write `"\\d"` for
regex) is a parse error, never a silently dropped backslash.

**Ranges are values** with a step and a direction, and spreading respects
both: `[...(0 to 10 by 2)]` is `[0, 2, 4, 6, 8]`, and
`[...(5 through 1 by -1)]` counts down to `[5, 4, 3, 2, 1]`.

---

## Pattern matching that tells the truth

`match` is an expression: it produces a value, tries arms in order, and
**errors if no arm matches** — include a `_` arm when "anything else" is
a real case. Patterns bind names, destructure arrays and maps, unpack
enum payloads, and take guards (`n when n < 0 => …`). The subjectless
form matches on conditions directly:

```vela
score := 87;
grade := match {
    score >= 90 => "A",
    score >= 80 => "B",
    _ => "F",
};
print(grade);   // B
```

The honesty rules (SPEC §12) are the design in miniature:

- A map pattern key that is **absent** does not match; a present `nil`
  does. Absence and emptiness are different facts.
- An enum pattern must name **exactly** the payload count.
- A name bound twice in one pattern must match the **same value** both
  times: `[a, a]` matches `[1, 1]`, not `[1, 2]`.
- A guard that cannot compare its value (say, `n < 0` when `n` is a list)
  **skips the arm**; a guard mistake such as an undefined name is a
  **runtime error**, not a silent skip. "This arm doesn't apply" and
  "this program is wrong" are different outcomes.

Likewise `x is Type` checks a built-in kind (`num`, `str`, `bool`,
`arr`, `map`, `set`, `range`, `fn`, `nil`, …) or a declared
record/enum/trait name — and an **unknown type name is an error**, not
silently `false`. A typo in a type check should not read as "no".

---

## No silent wrong answers

This is Vela's sharpest design stance, and most of SPEC §9–§12 is its
paper trail. The pattern: when the code asks for something impossible or
ambiguous, Vela stops and explains, rather than truncating, coercing, or
returning a placeholder that looks like data.

- **Bitwise operators** (`& | ^ << >> ~`) need whole numbers in 64-bit
  range. Fractions, `nan`/`inf`, and overflowing shifts are errors, never
  truncation.
- **`sorted`** cannot order `nan`, and a compare function returning `nan`
  is an error.
- **JSON** encodes what has a JSON form — a set as an array of members, a
  record as an object of its fields — and **throws** for functions,
  ranges, enum values, `nan`, and `inf`, instead of silently writing
  `null`. `json_parse` likewise rejects invalid escapes and lone
  surrogates. A cycle throws rather than recursing forever.
- **Conversion** comes in two honest flavors: `num(s)` throws on bad
  input; `try_num(s)` returns `nil`. You choose which failure mode you
  want; neither pretends the input was fine.
- **Equality is structural and deep.** Arrays and maps compare by
  contents, at any nesting depth; two separately built cyclic values with
  the same shape are equal; a native function equals itself
  (`print == print`). Printing a cyclic value shows `[...]` / `%{...}`
  instead of crashing.
- **Duplicate parameter names** are an error when the function is called,
  instead of the later parameter silently shadowing the earlier one.
- **Extreme nesting** (thousands of brackets or blocks) is a clean parse
  error, never a crash.
- **`assert`** checks a condition with an optional message, in either
  form: `assert(cond, "msg");` or `assert cond, "msg";`.

```vela
assert [1, 2] == [1, 2];
assert(3.0 == 3, "numbers compare by value");
print(print == print);   // true
```

Errors are part of the interface. Parse errors show the line, the source
line, a caret, and a syntax hint. Runtime errors show the line, source,
and caret, name the specific cause (including operand kinds for operator
errors), and print a bounded call stack when the failure is inside
functions. The goal is that the error message alone tells you what
happened and how to fix it — TUTORIAL Part K walks through the common
ones.

`throw`/`try`/`catch` handle errors you expect, and `defer` schedules
cleanup that runs on scope exit — normal, error, or `->` return — in
last-in, first-out order. Put `defer` inside the function or block whose
exit it should guard:

```vela
work() ==> {
    defer print("cleanup");
    print("body");
    -> 1;
};
print(work());
```

---

## Modules and the host: explicit reach

Programs split across files with `import`. Paths resolve relative to the
importing file's directory first, then the current working directory,
then each `VELA_PATH` folder, then beside the `vela` executable (which
is how `std/` is found from any project folder); modules are cached by
resolved path, and circular
imports are a runtime error. Selective import binds only the names you
list, and asking for a name the module does not provide is an error.

```vela
import { upper } from "std/str.vel";
print(upper("hi"));
```

That snippet — like the `std/` library generally — assumes it runs where
`std/` can be found: from the repository root, or with `std/` copied next
to your program. The standard library ships as ordinary `.vel` files, not
embedded in the interpreter; that keeps it readable and hackable, at the
honest cost that the files have to be present. TUTORIAL Part E covers
imports and what ships in `std/`.

The library is 71 modules with 703 public functions, and it follows
the same checked-edges stance as the core: bad input throws a message
naming the function instead of being quietly rounded, clamped,
swapped, or stringified into a plausible wrong answer, and each
module header states whether a function mutates what you pass in or
returns a new value. Units are honest too — the built-in `now()` is
milliseconds since the epoch, while `std/time`'s `now_sec()` is true
seconds.

Host access is through named builtins — files (`read_file`, `write_file`,
`list_dir`), environment (`getenv`, `setenv`), time (`now`, `sleep`),
program (`args()`, `exit`, `platform`), and process execution (`run`,
which runs a shell command — treat it with the care that deserves).
Nothing reaches the host implicitly; if a program touches the outside
world, a builtin name in the source says so. The builtin inventory is
TUTORIAL Part I; visual art (the `draw … by …` block, shapes, saving
BMP/PPM) is Part H. Neither is duplicated here.

---

## Design stance, and its limits

1. **Explicitness** — binding versus mutation, explicit returns, explicit
   host access. What a program does should be visible in what it says.
2. **Own syntax** — words for control flow, a few load-bearing symbols,
   not a thin skin over another language.
3. **Compact core, checked edges** — a small set of value kinds and
   control forms, with records/enums/traits/tuples as opt-in structure,
   and errors instead of silent wrong answers at every boundary.
4. **Practical builtins** — scripting, text, math, files, process, and
   drawing, without ceremony.

The limits are the other side of the same choices. Vela is interpreted:
no compile-to-machine-code step (`vela build` bundles the interpreter
with your program into one standalone file), no central package
registry (`vela pkg` fetches from an address or a local registry index
into `packages/`), and no separate type-checking phase — annotations
are runtime checks. It is dynamically typed, so shape
mistakes surface when the code runs, which is exactly why the runtime
errors are written to be read. And the standard library is files on
disk, not magic: programs that import `std/…` need those files reachable.

---

## Summary

Vela is a dynamically typed, interpreted language whose syntax states its
intent: `:=` for fixed names, `<-` for names that change, words for
control flow, `|>` for data flowing left to right, `->` for returns.
Data is flexible by default (maps, arrays, sets, tuples, UTF-8 strings,
ranges) and fixed when you declare it so (records, enums, traits), with
`match` and `is` checking shapes honestly. Evaluation is eager and
sequential under nested lexical environments, and when the code asks for
something impossible, Vela errors with an explanation instead of
answering silently and wrongly.

To go further: **[TUTORIAL.md](TUTORIAL.md)** to learn it,
**[SPEC.md](SPEC.md)** for the exact rules, and
[`examples/`](examples/) to see it run.
