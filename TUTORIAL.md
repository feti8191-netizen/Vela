# Vela — Complete Language Tutorial

This tutorial teaches the whole language, part by part: names, decisions,
loops, functions (including lambdas, closures, and recursion), collections,
modules, errors, records, enums, pattern matching, traits, and drawing.
In each part you get what a feature is for, how it works, what commonly
goes wrong, short examples you can run, and exercises with solutions.

You do not need to finish everything in one day. Follow the parts in order
if you are new: **A → B → C → D**, then **E → F → G**. Jump to **H** when
you want to draw (it only needs Parts A–D, plus the import idea from E1
for its last helper section).

Vela is **interpreted**: you write text in a `.vel` file (or the REPL), and
`./vela` runs it immediately. There is no separate compile step.

You need a C++17 compiler and `make` to build Vela once, from the repo root:

```bash
make
./vela                  # interactive REPL
./vela my_program.vel   # run a file
```

The build can take a minute or two and prints little while it works; that
is normal. `./vela --version` should print `Vela 1.10.0`.

**How to read the examples.** Every `vela` block is a complete program.
After it, an **Output:** block shows exactly what it prints, so you can
check your run. Save the block in a file (for example `try.vel`) in the
repo root and run `./vela try.vel`, or paste it into the REPL.

> **Where imports look.** Imports like `import "std/math.vel"` are
> resolved relative to the file doing the import, then your current
> working directory, then each folder in the `VELA_PATH` environment
> variable, and finally relative to the folder containing the `vela`
> program itself. That last step means `std/...` works from any folder,
> as long as `std/` sits beside the binary — you do not need to copy it
> or run from the repo root. Part E explains this in full.

---

# Part A — Foundations

## A1. What kind of language Vela is

Vela is a **general-purpose scripting language** with:

- **Dynamic types** — a name can hold a number, string, array, etc.; the kind is known at runtime.
- **Explicit binding** — creating a name and changing a name use different operators (`:=` vs `<-`).
- **Functions as values** — a function remembers the names around where it was defined (a *closure*, taught in C5), and can be passed to other functions.
- **Its own syntax** — keywords and shapes are not copied from Python or JavaScript. There is no `for` loop; `repeat` does that job (Part B).

A program is a list of **statements** executed from top to bottom. Statements may contain **expressions** (things that produce a value).

---

## A2. Comments and layout

```vela
// Everything after // on a line is ignored.
print("still runs");
```

**Output:**

```text
still runs
```

- In a file, statements **must** end with **`;`** — leaving it out is a syntax error (`expected ';' after expression`). Only the REPL lets you omit it.
- Blocks use **`{` … `}`**.
- Whitespace is mostly free; indentation is for humans, not enforced by the language.

---

## A3. Tokens — what the language actually reads

When Vela opens your file, the **lexer** cuts the text into **tokens** (keywords, names, numbers, operators). You do not need to memorize this section now — skim it, and come back when a parse error mentions a word you used as a name.

### Keywords (reserved)

These words always mean syntax, never a normal variable name:

| Keywords | Purpose |
|----------|---------|
| `when` `else` `unless` | Conditions |
| `loop` `repeat` `until` | Loops |
| `from` `to` `through` `by` `in` | Pieces of `repeat` / membership |
| `stop` `bail` `next` `skip` | Loop control |
| `and` `or` `not` | Logic (same as `&&` `\|\|` `!`) |
| `is` | Type / state tests |
| `try` `catch` `throw` `assert` | Errors |
| `defer` | Cleanup on scope exit |
| `match` | Pattern matching |
| `record` `new` `enum` `trait` `impl` | Structured types |
| `import` `as` | Modules |
| `draw` | Drawing block (Part H) |
| `for` | Reserved for `impl Trait for Type` (G3) — **not** a loop |
| `true` `false` `nil` | Literal values |

Two traps worth knowing on day one:

- **`for` is not a loop.** `for i in xs { ... }` is a syntax error. Use `repeat i in xs { ... }` (B4).
- `times` is **not** reserved — it only has its special meaning in `repeat 3 times`. `times := 1;` is legal, though confusing; pick another name.

**Important:** because `from`, `to`, `by`, `new`, `in`, … are keywords, you **cannot** use them as parameter or variable names. This is wrong (shown as plain text because it does not run):

```text
replace_all(s, from, to) ==> ...   // BAD: from/to are keywords
replace_all(s, src, dst) ==> ...   // GOOD
```

Built-in names (`print`, `log`, `exp`, `INF`, …) are pre-bound and fixed, but not reserved: `log := [];` shadows one fixed in the current scope, and a parameter named `log` is an ordinary changeable parameter. Inside a function `log <- [];` creates a changeable local that shadows it; only at top level does that fail, with an error that says so and lists the options (rename, `:=` shadow, or parameter). Using a reserved word as a name likewise errors with the reason and a suggested rename, e.g. `from_value`.

### Operators and punctuation

| Token | Role |
|-------|------|
| `:=` | Bind a **fixed** name |
| `<-` | Bind or update a **changeable** name |
| `==>` | Start a function body |
| `->` | Return a value from a function |
| `\|>` | Pipe: send left value into a call (C4) |
| `=>` | A `match` arm (G2) |
| `...` | Spread / rest (D5) |
| `?.` | Optional field access — `nil` instead of an error (D2) |
| `??` | Fallback when the left side is `nil` (D2) |
| `? :` | Ternary choice: `cond ? a : b` (A7) |
| `:` | Slice bounds `xs[1:3]` (D5), map entries, type notes |
| `+ - * / % **` | Arithmetic (`**` is power) |
| `== != < <= > >=` | Comparison |
| `&& \|\| !` | Logic (also `and` `or` `not`) |
| `& \| ^ << >> ~` | Bitwise, whole numbers only (A7) |
| `.` | Field or method access |
| `[]` | Indexing or array literal |
| `%{ }` | Map literal |
| `#{ }` | Set literal |
| `()` | Grouping, function calls, tuples `(a, b)` (D5) |
| `,` `;` | List separator / end of statement |

### Literals (raw values in source)

- Numbers: `42`, `3.14` (one kind, `num` — see A7 for how they print)
- Strings: `"hello"` (supports `${expr}` interpolation, taught in A6)
- Booleans: `true`, `false`
- Nothing: `nil`
- Array: `[1, 2, 3]`
- Map: `%{key: value}`
- Set: `#{1, 2}`

Notice how each kind **prints** — maps print with `%{...}` and quoted keys, sets with `#{...}`:

```vela
print(42);
print("hi");
print([1, 2]);
print(%{a: 1});
print(#{1, 2});
```

**Output:**

```text
42
hi
[1, 2]
%{"a": 1}
#{1, 2}
```

---

## A4. Names: `:=` and `<-` (critical)

Vela forces you to say whether a name is **fixed** or **changeable**.

| Syntax | Meaning |
|--------|---------|
| `name := expression` | Create `name` **once**. It cannot be assigned again with `<-`. Creating it again with `:=` in the same scope is an error. |
| `name <- expression` | Create `name` as **mutable**, or **update** it if it already exists as mutable. |

```vela
title := "Vela";
count <- 0;
count <- count + 1;
print(title, count);
```

**Output:**

```text
Vela 1
```

Why this exists:

- Bugs from accidental reassignment are harder when constants are truly fixed.
- Readers can see intent: `:=` means "this should not change."

**In plain words:**

- `:=` is "make a name and lock it."
- `<-` is "make a name I can update" or "update that name."

Rules to memorize:

1. Prefer `:=` for values that should stay the same (names, titles, fixed config).
2. Use `<-` for counters, accumulators, flags, loop state.
3. Do not mix: `x := 1` then `x <- 2` is an error (`cannot change 'x' — it was created with :=`).
4. Do not re-`:=` the same name in the same scope (`cannot use := on 'x' again`).

If the language says *cannot change 'x' — it was created with :=*, you chose the wrong operator when `x` was first created. Create it with `<-` if it must change later.

**Scope and shadowing.** A name created inside a `{ ... }` block lives only there. Creating the same name inside a block *shadows* the outer one inside that block; the outer name is untouched:

```vela
x := 1;
when true {
    x := 2;
    print(x);
}
print(x);
```

**Output:**

```text
2
1
```

One more warning, explained fully in D6: a fixed name can still point at changeable *contents*. `xs := [1]; push(xs, 2);` is legal — the name `xs` never changes, but the array it points at grows.

---

## A5. Values and `type` / `is`

Every value has a **kind** at runtime. `type(value)` returns its name as a string. These are the exact strings — note `arr` (not "array") and `fn` (not "function"):

| Kind | `type(...)` returns | Example value |
|------|--------------------|---------------|
| nothing | `nil` | `nil` |
| number | `num` | `42`, `3.14` |
| string | `str` | `"hi"` |
| boolean | `bool` | `true` |
| array (also tuples, D5) | `arr` | `[1, 2]` |
| map | `map` | `%{a: 1}` |
| set | `set` | `#{1, 2}` |
| function | `fn` | `print` |
| range | `range` | `0 to 3` (D5) |
| record instance | the record's name | `Point` (Part G) |
| enum variant | `str` when printed as a value; test with `is` | `Status.Ok` (G2) |

```vela
print(type(3));
print(type("a"));
print(type([1]));
print(type(print));
print(3 is num);
print("" is empty);
print(nil is nil);
```

**Output:**

```text
num
str
arr
fn
true
true
true
```

`is` asks "what kind of thing is this?" or "is it empty?" — not "are these two numbers equal?" (use `==` for that). Valid right-hand sides: `num`, `str`, `bool`, `arr` (or `array`), `map`, `set`, `range`, `fn` (or `function`), `nil`, `empty`, `not empty`, and any record or enum name you declared. An unknown name is a runtime error (`unknown type 'banana' in 'is' check`), so a typo will not silently pass. `any` always matches: `1 is any` is `true`. A declared trait name also works: `x is Trait` is true when the record type implements that trait.

```vela
print([1] is arr, [1] is array, print is fn, [1] is not empty);
```

**Output:**

```text
true true true true
```

---

## A6. Print, say, input, and building strings

`print` writes its arguments separated by spaces, then a newline. `say` is the same thing under a friendlier name.

```vela
print("value:", 42);
say("say is an alias of print");
```

**Output:**

```text
value: 42
say is an alias of print
```

**String interpolation** is how you build messages: inside a string, `${expression}` is replaced by that expression's value. Learn it now — the rest of the tutorial uses it everywhere.

```vela
name := "Vela";
print("Hello, ${name}!");
print("2 + 2 = ${2 + 2}");
```

**Output:**

```text
Hello, Vela!
2 + 2 = 4
```

**Reading a line from the user:** `ask("prompt")` (alias `readline`) prints the prompt, waits for a line, and returns it as a string — or `nil` when input ends (EOF, for example Ctrl-D / Ctrl-Z, or a piped input that runs out). This program is runnable; type a name and press Enter:

```vela
name := ask("Name: ");
when name == nil {
    print("no input given");
}
else {
    print("Hello, ${name}!");
}
```

**Sample session** (you type `Ada`):

```text
Name: Ada
Hello, Ada!
```

The `nil` check matters: without it, `"Hello, ${name}!"` would print `Hello, nil!` at end of input instead of failing loudly — and math on `nil` is an error.

Turning text into a number **safely**:

| Function | Behavior |
|----------|----------|
| `try_num(text)` | Returns a number, or `nil` if the text is not a number |
| `num(text)` | Returns a number, or **throws** on bad input |

```vela
n := try_num("12");
print(n);
bad := try_num("nope");
print(bad);
```

**Output:**

```text
12
nil
```

The full safe-input pattern — ask, convert, check for `nil`, then use:

```vela
age_text := ask("Age: ");
age := try_num(age_text);
when age == nil {
    print("that is not a number");
}
else {
    print("next year: ${age + 1}");
}
```

**Sample session** (you type `36`):

```text
Age: 36
next year: 37
```

**Never** do `try_num(input) + 1` without checking `nil` first — that is the `cannot use '+' with nil` error in Part K.

Conversions the other way: `str(42)` gives `"42"`, `num("42")` gives `42`, and `bool(x)` applies the truthiness rules from A7.

```vela
print(str(42), num("42"), bool(1), bool(0));
```

**Output:**

```text
42 42 true false
```

---

## A7. Operators, truthiness, and precedence

Arithmetic works on numbers. `+` also joins strings, and if one side is a string the other side is converted to text. Arrays do **not** add: `[1] + [2]` is an error (use spread, D5, to combine lists).

```vela
print(2 + 3 * 4);
print(2 ** 10);
print(7 % 3);
print(1 < 2);
print("a" + "b");
print("n=" + 42);
```

**Output:**

```text
14
1024
1
true
ab
n=42
```

Division or modulo by zero raises a runtime error (`division by zero`); Part F shows how to catch it.

**How numbers print.** Integers and decimals are one kind (`num`). Whole values print without a decimal point, and decimals print with enough digits to read back as exactly the same number (so `0.1 + 0.2` honestly shows its binary-floating-point tail):

```vela
print(3.0, 1 / 3, 0.1 + 0.2);
```

**Output:**

```text
3 0.3333333333333333 0.30000000000000004
```

**Precedence** (what binds tightest): `**` first, then `* / %`, then `+ -`, then comparisons, then `and`, then `or`. When in doubt, use parentheses — they always win and make intent clear.

```vela
print(2 + 3 * 4, (2 + 3) * 4, 2 ** 3 ** 2);
```

**Output:**

```text
14 20 512
```

**Logic and short-circuit.** `and`/`or` (also `&&`/`||`) stop as soon as the answer is known: the right side is not evaluated when it cannot change the result. That makes `x != nil and x > 0` safe.

```vela
print(true and not false);
print(false or true);
print(false and (1 / 0 == 0));
print(true or (1 / 0 == 0));
```

**Output:**

```text
true
true
false
true
```

(The last two would error if the division ran — it never does.)

**Truthiness.** In a condition, these are **false**: `false`, `nil`, `0`, `""` (empty string), and `[]` (empty array). Everything else is true — including `"x"`, `[0]`, and negative numbers. `bool(x)` shows the same rule as a value.

```vela
when 0 { print("zero is true"); } else { print("0 is false"); }
when "" { print("empty is true"); } else { print("empty string is false"); }
when [] { print("empty list is true"); } else { print("empty array is false"); }
when "x" { print("x is true"); }
print(bool(0), bool(""), bool([]), bool("x"));
```

**Output:**

```text
0 is false
empty string is false
empty array is false
x is true
false false false true
```

**Comparing different kinds.** `==` across kinds is simply `false`. But ordering with `<` across kinds **throws** — convert first with `try_num` / `num`.

```vela
print(1 == "1");
print(1 == 1, "a" < "b");
```

**Output:**

```text
false
true true
```

**Membership** with `in`:

```vela
print(2 in [1, 2, 3]);
print("x" in %{x: 1});
```

**Output:**

```text
true
true
```

**Ternary choice:** `condition ? value_if_true : value_if_false` is an expression, handy for picking a label:

```vela
score := 87;
print(score >= 80 ? "pass" : "retry");
```

**Output:**

```text
pass
```

**Bitwise operators** work on whole numbers only: `&` (and), `|` (or), `^` (xor), `<<` / `>>` (shift), `~` (not). You may never need them, but examples use them, so here is the shape:

```vela
print(5 & 3, 5 | 2, 5 ^ 1, 1 << 4, 16 >> 2);
```

**Output:**

```text
1 7 4 16 4
```

### Exercises — Part A

1. Create a fixed `name` and a changeable `visits` counter. Add 1 to `visits` twice and print a greeting with `${...}` that includes both.
2. Predict, then run: what do `type([1])`, `bool("")`, and `"n=" + 42` print?
3. Write the safe-input pattern: ask for a number, print its double, or print `not a number` if `try_num` returns `nil`.

<details>
<summary>Solutions — Part A</summary>

1.

```vela
name := "Ada";
visits <- 0;
visits <- visits + 1;
visits <- visits + 1;
print("Hello ${name}, visits: ${visits}");
```

**Output:**

```text
Hello Ada, visits: 2
```

2.

```vela
print(type([1]), bool(""), "n=" + 42);
```

**Output:**

```text
arr false n=42
```

3. (Type `21` when asked.)

```vela
text := ask("Number: ");
n := try_num(text);
when n == nil {
    print("not a number");
}
else {
    print(n * 2);
}
```

**Sample session:**

```text
Number: 21
42
```

</details>

### Mini checklist after Part A

- [ ] I can create a fixed name with `:=` and a counter with `<-`
- [ ] I know `try_num` can return `nil`, and I check before math
- [ ] I can print values and build a string with `${...}`
- [ ] I know keywords and built-in names cannot be reused as my names
- [ ] I know `0`, `""`, `[]`, and `nil` are false in a condition

---

# Part B — Control flow

## B1. `when` / `else when` / `else`

`when` is how Vela makes a **decision**.

**What it is for:** run one block of code only if a condition is true; optionally handle other cases with `else when` and `else`.

It **always** needs a condition expression before `{`.
Think of it as: *when this is true, do that.*

```vela
x := -3;
when x > 0 {
    print("positive");
}
else when x < 0 {
    print("negative");
}
else {
    print("zero");
}
```

**Output:**

```text
negative
```

**How the chain works:**

1. Test the first `when`. If true, run its block and skip the rest of the chain.
2. Otherwise test each `else when` in order.
3. If none matched and there is `else`, run `else`.

What goes wrong for beginners:

- Writing `when { ... }` with no condition → syntax error (`when needs a condition before '{'`).
- Code **after** a `when` block still runs unless it is inside that block. Vela does not stop the whole program just because a `when` finished.
- Chain with `else when`, not a second bare `when`, if you want **only one** branch to run.
- `==` across kinds is `false`, but `<` across kinds throws (A7) — convert text to numbers before ordering them.
- Remember truthiness (A7): `when 0 { ... }` never runs its block.

## B2. `unless`

`unless condition { body }` means "run body when condition is **false**." Use it when the negative reading is clearer than `when not ...`.

```vela
ready := false;
unless ready {
    print("still setting up");
}
```

**Output:**

```text
still setting up
```

## B3. `loop`, `stop`, `next`

**What it is for:** keep doing something until you decide to leave — menus, games, "read input until quit", and so on.

`loop { ... }` repeats **forever** until `stop` (or `bail`) runs.

| Word | Alias | Meaning |
|------|-------|---------|
| `stop` | `bail` | Leave the loop entirely |
| `next` | `skip` | Skip the rest of this iteration, continue looping |

```vela
n <- 0;
loop {
    n <- n + 1;
    when n == 2 { next; }
    when n > 3 { stop; }
    print(n);
}
```

**Output:**

```text
1
3
```

**How to read this example:**

- Each time around, `n` grows by 1.
- When `n` is 2, `next` jumps to the next round (nothing is printed for 2).
- When `n` is greater than 3, `stop` ends the loop.
- So the printed values are 1 and 3.

Using `stop` or `next` **outside** any loop is a runtime error (`'stop'/'bail' only works inside a loop or repeat`). Unusually, that error prints without a line number or caret.

**Pattern — read until the user quits:**

Put `ask` **inside** the loop so each turn asks again. If you ask once *before* the loop, the same answer is reused forever. Also handle `nil` (end of input) or the loop never ends on EOF:

```vela
loop {
    line := ask("Say something (exit to quit): ");
    when line == nil or line == "exit" { stop; }
    print("you said: ${line}");
}
print("bye");
```

**Sample session** (you type `hello`, then `exit`):

```text
Say something (exit to quit): hello
you said: hello
Say something (exit to quit): exit
bye
```

## B4. `repeat` forms

`repeat` is the structured loop. The one thing to memorize: **`to` excludes the end value, `through` includes it.**

**Inclusive range with `through`** — 0, 1, 2, **3**:

```vela
repeat i from 0 through 3 {
    print(i);
}
```

**Output:**

```text
0
1
2
3
```

**Exclusive range with `to`, plus step `by`** — stops *before* 10, so no 10:

```vela
repeat i from 0 to 10 by 2 {
    print(i);
}
```

**Output:**

```text
0
2
4
6
8
```

**Counting down needs a negative step.** Without `by -1`, `repeat i from 3 to 0` runs zero times (it counts up from 3 and is already past 0) and prints nothing:

```vela
repeat i from 3 to 0 by -1 {
    print(i);
}
print("done");
```

**Output:**

```text
3
2
1
done
```

A step of `by 0` is an error (`range step cannot be 0`) — it would never finish.

**Over a collection** — each item in turn. This is Vela's replacement for a `for` loop:

```vela
repeat item in ["a", "b"] {
    print(item);
}
```

**Output:**

```text
a
b
```

**Fixed count:**

```vela
repeat 3 times {
    print("tick");
}
```

**Output:**

```text
tick
tick
tick
```

## B5. `until`

`until condition { body }` repeats the body while the condition is false, checking before each round. It is `loop` with the exit test written up front:

```vela
n <- 0;
until n >= 3 {
    print(n);
    n <- n + 1;
}
```

**Output:**

```text
0
1
2
```

### Exercises — Part B

1. Classify a number: print `negative`, `zero`, `small` (1–9), or `big` (10+) for `n := 7;` using a `when` chain. Then change `n` and check another branch.
2. Print a countdown `5 4 3 2 1` (one per line) then `go`, using `repeat ... by -1` and `through` so 1 is included.
3. Print only the even numbers from 0 through 10 using `repeat` and `next`.

<details>
<summary>Solutions — Part B</summary>

1.

```vela
n := 7;
when n < 0 { print("negative"); }
else when n == 0 { print("zero"); }
else when n < 10 { print("small"); }
else { print("big"); }
```

**Output:**

```text
small
```

2.

```vela
repeat i from 5 through 1 by -1 {
    print(i);
}
print("go");
```

**Output:**

```text
5
4
3
2
1
go
```

3.

```vela
repeat i from 0 through 10 {
    when i % 2 != 0 { next; }
    print(i);
}
```

**Output:**

```text
0
2
4
6
8
10
```

</details>

---

# Part C — Functions

## C1. Declaring and calling

**What it is for:** give a name to a reusable piece of work so you do not copy the same code.

```vela
add(a, b) ==> a + b;
print(add(2, 3));
```

**Output:**

```text
5
```

**Pieces of a function declaration:**

1. **Name** — `add`
2. **Parameters** — `(a, b)` — names for incoming values (keywords like `from`/`to` cannot be parameter names, A3)
3. **`==>`** — "here is the body"
4. **Body** — either one expression (`a + b`), whose value is returned, or a block `{ ... }`

Call with `name(arg1, arg2)`. Arguments are matched left to right. Calling with the wrong number of arguments is an error that says what it expected: `function 'add' expects 2 arguments, got 1`.

## C2. Block body, `->`, and returning nothing

With a block body, `-> expression;` returns from the **current function** immediately:

```vela
abs_val(x) ==> {
    when x < 0 { -> -x; }
    else { -> x; }
};
print(abs_val(-5));
```

**Output:**

```text
5
```

If a block body finishes without `->`, the function returns `nil`. That is fine for functions that only *do* something (like print), but if you expected a value, a missing `->` is the first thing to check:

```vela
announce(msg) ==> {
    print("note: ${msg}");
};
result := announce("saved");
print(result);
```

**Output:**

```text
note: saved
nil
```

Parameters are local names: changing one inside the function (`x <- x + 1;`) does not affect the caller's variable. But if a parameter points at an array or map, changing its *contents* is visible to the caller — that is aliasing, D6.

## C3. Default, named, and typed parameters

A parameter with `:= value` has a **default**, used when the argument is omitted. Defaults must come last (trailing):

```vela
greet(name, greeting := "Hi") ==> {
    print("${greeting}, ${name}");
};
greet("Ada");
greet("Ada", "Hello");
```

**Output:**

```text
Hi, Ada
Hello, Ada
```

Arguments can also be given **by name** with `:=`, in any order — useful when a call would otherwise be a mystery row of values:

```vela
greet(who, greeting := "Hi") ==> "${greeting}, ${who}";
print(greet(who := "Ada"));
print(greet(greeting := "Hello", who := "Ada"));
```

**Output:**

```text
Hi, Ada
Hello, Ada
```

A parameter can declare its kind with `: kind`, and the return kind goes after the parameter list. These are checked at runtime; a wrong kind throws (`binding type mismatch: expected num, got str`). `any` means "no check" and is only valid here, not with `is` (A5):

```vela
square(n: num) : num ==> n * n;
print(square(4));
```

**Output:**

```text
16
```

## C4. Pipe `|>`

`x |> f` means `f(x)`. With extra arguments, `x |> f(y)` means `f(x, y)` — the piped value becomes the **first** argument. Pipes chain left to right, which reads like a recipe:

```vela
double(n) ==> n * 2;
inc(n) ==> n + 1;
sub(a, b) ==> a - b;
print(5 |> double);
print(5 |> double |> inc);
print(10 |> sub(3));
```

**Output:**

```text
10
11
7
```

## C5. Lambdas and closures — functions as values

A **lambda** is a function without a name: `(params) ==> body`. Store it in a name, or pass it straight to another function:

```vela
square := (n) ==> n * n;
print(square(4));
print(type(square));
```

**Output:**

```text
16
fn
```

This unlocks the collection builtins from Part D. `map` transforms each item, `filter` keeps items where the function returns true, and `reduce` folds a list into one value starting from a seed:

```vela
nums := [1, 2, 3, 4];
print(map(nums, (n) ==> n * n));
print(filter(nums, (n) ==> n % 2 == 0));
print(reduce(nums, (total, n) ==> total + n, 0));
print(sorted([3, 1, 2]));
print(sorted([3, 1, 2], (a, b) ==> b - a));
```

**Output:**

```text
[1, 4, 9, 16]
[2, 4]
10
[1, 2, 3]
[3, 2, 1]
```

(`sorted` with a compare function: return a negative number if `a` should come first — `b - a` gives descending order.)

A **closure** is a function that remembers names from where it was defined, even after that code has finished. Here each call to `make_adder` captures its own `n`:

```vela
make_adder(n) ==> (x) ==> x + n;
add5 := make_adder(5);
add10 := make_adder(10);
print(add5(1), add10(1));
```

**Output:**

```text
6 11
```

Closures can also hold private, changeable state — a counter nobody else can touch:

```vela
make_counter() ==> {
    c <- 0;
    -> () ==> {
        c <- c + 1;
        -> c;
    };
};
ctr := make_counter();
print(ctr(), ctr(), ctr());
```

**Output:**

```text
1 2 3
```

## C6. Recursion

A function may call itself. Every recursive function needs a **base case** that stops the calls, and a step that moves toward it:

```vela
fact(n) ==> {
    when n <= 1 { -> 1; }
    -> n * fact(n - 1);
};
print(fact(5));
```

**Output:**

```text
120
```

Read it as: `fact(5)` is `5 * fact(4)`, which is `5 * 4 * fact(3)`, … down to `fact(1)` = 1. Forget the base case and the calls never stop — Vela eventually errors instead of hanging forever. Recursion shines on nested data; for simple counting, `repeat` (B4) is usually clearer.

### Exercises — Part C

1. Write `sum_list(xs)` two ways: once with `repeat`, once with `reduce` and a lambda. Check both on `[1, 2, 3, 4]`.
2. Write `make_multiplier(k)` returning a closure, then print `triple(7)` where `triple := make_multiplier(3);`.
3. Write recursive `count_down(n)` that prints `n`, then calls itself with `n - 1`, stopping at 0. Print `go` at the end.

<details>
<summary>Solutions — Part C</summary>

1.

```vela
sum_loop(xs) ==> {
    total <- 0;
    repeat x in xs { total <- total + x; }
    -> total;
};
sum_reduce(xs) ==> reduce(xs, (total, x) ==> total + x, 0);
print(sum_loop([1, 2, 3, 4]), sum_reduce([1, 2, 3, 4]));
```

**Output:**

```text
10 10
```

2.

```vela
make_multiplier(k) ==> (x) ==> x * k;
triple := make_multiplier(3);
print(triple(7));
```

**Output:**

```text
21
```

3.

```vela
count_down(n) ==> {
    when n == 0 {
        print("go");
        -> nil;
    }
    print(n);
    -> count_down(n - 1);
};
count_down(3);
```

**Output:**

```text
3
2
1
go
```

</details>

---

# Part D — Collections and strings

## D1. Arrays

**What it is for:** an ordered list of values — scores, lines of text, points, anything in sequence.

```vela
xs := [10, 20, 30];
print(xs[0]);
print(len(xs));
push(xs, 40);
print(xs);
```

**Output:**

```text
10
3
[10, 20, 30, 40]
```

**Index:** `xs[0]` is the first item, `xs[1]` the second. Negative indexes count from the end: `xs[-1]` is the last item. Asking for an index outside the list is an error (`array index out of bounds`, with a hint about `len(xs) - 1` and negative indexes). Assign into a slot with `<-`:

```vela
xs := [10, 20, 30];
print(xs[-1]);
xs[1] <- 99;
print(xs);
print(pop(xs));
print(xs);
```

**Output:**

```text
30
[10, 99, 30]
30
[10, 99]
```

`pop` removes and returns the last item; popping an empty array errors (`pop from empty array`) — guard with `when len(xs) > 0`.

Useful builtins (full list in Part I): `push`, `pop`, `map`, `filter`, `reduce`, `sum`, `sorted`, `reverse`, `unique`, `flatten`, `zip`, `enumerate`, `chunks`, `windows`, `all`, `any`, `find`. The ones taking a function (`map`/`filter`/`reduce`/`all`/`any`/`find`) need a lambda from C5. For example, `enumerate` pairs each item with its index, and `zip` pairs two lists:

```vela
print(enumerate(["a", "b"]));
print(zip([1, 2], ["a", "b"]));
print(sum([1, 2, 3]), unique([1, 1, 2]), reverse([1, 2, 3]));
```

**Output:**

```text
[[0, "a"], [1, "b"]]
[[1, "a"], [2, "b"]]
6 [1, 2] [3, 2, 1]
```

## D2. Maps

A map connects **keys** to values. Bare keys in `%{name: ...}` become string keys. Read with `person.name` or `person["name"]`:

```vela
person := %{name: "Ada", age: 36};
print(person.name);
print(person["age"]);
print(keys(person));
print(has(person, "name"));
```

**Output:**

```text
Ada
36
["age", "name"]
true
```

Note `keys` comes back **sorted** (`age` before `name`), not in the order you wrote them. Maps always print and iterate in sorted key order — predictable, but do not expect insertion order.

**Missing keys give `nil`**, they do not error (records in Part G are stricter). That makes two operators useful:

- `m?.field` — optional access: `nil` if any step is missing, instead of an error.
- `value ?? fallback` — use `fallback` only when the left side is `nil`. (`0 ?? 99` is `0`, because `0` is a real value.)

```vela
cfg := %{host: "localhost"};
print(cfg.port);
print(cfg.port ?? 8080);
print(cfg.missing?.deep);
print(0 ?? 99);
cfg.port <- 9090;
print(cfg);
```

**Output:**

```text
nil
8080
nil
0
%{"host": "localhost", "port": 9090}
```

`cfg.port <- 9090;` **adds** a new key (or updates an existing one) — even though `cfg` was created with `:=`, because the name is fixed, not the contents (D6).

Iterating a map yields `[key, value]` pairs, in sorted key order. Destructure each pair (D5) to get the pieces:

```vela
scores := %{bob: 2, ada: 5};
repeat [name, score] in scores {
    print(name, score);
}
print(values(scores), len(scores));
```

**Output:**

```text
ada 5
bob 2
[5, 2] 2
```

## D3. Sets

A set holds each value at most once. Membership is typed: `1` and `"1"` are different members.

```vela
s := #{1, 2, 3};
print(set_has(s, 2));
print(set_union(s, #{3, 4}));
print(union(#{1, 2}, #{2, 3}), intersect(#{1, 2}, #{2, 3}), difference(#{1, 2}, #{2}));
```

**Output:**

```text
true
#{1, 2, 3, 4}
#{1, 2, 3} #{2} #{1}
```

`set_union`/`set_intersect`/`set_difference` and the shorter `union`/`intersect`/`difference` are the same operations. `set_add`, `set_remove`, and `set(...)` (build a set from a list) round out Part I's set list.

## D4. Strings

```vela
print(len("abc"));
print(upper("hi"));
print(contains("vela", "el"));
print(split("a,b,c", ","));
print(join(["a", "b"], "-"));
```

**Output:**

```text
3
HI
true
["a", "b", "c"]
a-b
```

More string tools: `lower`, `trim`, `starts_with`, `ends_with`, `index_of`, `replace`, `substr`, `chars`, `pad_left`, `pad_right` (Part I). `join` is a string builtin — it joins a list *into* a string.

**Indexing and slicing** work like arrays, by character. Text is UTF-8 and counted by character, not byte:

```vela
print("hello"[1], "hello"[1:3]);
print(len("héllo"), chars("hé"));
print(trim("  x  "), replace("aaa", "a", "b"), substr("hello", 1, 3));
```

**Output:**

```text
e el
5 ["h", "é"]
x bbb ell
```

**Escapes** inside strings: `\n` newline, `\t` tab, `\"` quote, `\\` backslash (also `\r`, `\b`, `\f`, `\0`, `\uXXXX`). Any other escape is a parse error, so a stray backslash fails loudly instead of silently changing your text:

```vela
print("line one\nline two");
print("she said \"hi\"");
```

**Output:**

```text
line one
line two
she said "hi"
```

Interpolation (`${...}`, A6) is still the clearest way to build messages — clearer than many `+` concatenations.

## D5. Slices, spread, destructuring, tuples, ranges

**Slices** copy part of a list or string: `xs[start:end]` (end excluded, like `to`), `xs[::step]`, and `xs[::-1]` for reversed:

```vela
letters := ["a", "b", "c", "d", "e"];
print(letters[1:4]);
print(letters[::-1]);
print(letters[::2]);
```

**Output:**

```text
["b", "c", "d"]
["e", "d", "c", "b", "a"]
["a", "c", "e"]
```

**Spread** `...` pours one list into another — this is also how you copy a list (D6) or combine lists, since `[1] + [2]` errors:

```vela
xs := [1, 2];
ys := [...xs, 3, 4];
print(ys);
print([...xs, ...ys]);
```

**Output:**

```text
[1, 2, 3, 4]
[1, 2, 1, 2, 3, 4]
```

**Destructuring** unpacks a list or map into names in one statement. `...rest` collects what is left:

```vela
[head, ...tail] := [1, 2, 3, 4];
print(head, tail);
user := %{name: "Ada", role: "engineer"};
%{"name": nm, "role": role} := user;
print(nm, "is an", role);
```

**Output:**

```text
1 [2, 3, 4]
Ada is an engineer
```

**Tuples** `(a, b)` are fixed sequences, mainly for returning several values at once. Honest note: a tuple *is* an array underneath — it prints like one and `type` says `arr`. Destructure it at the call site:

```vela
minmax(xs) ==> {
    lo <- xs[0];
    hi <- xs[0];
    repeat x in xs {
        when x < lo { lo <- x; }
        when x > hi { hi <- x; }
    }
    -> (lo, hi);
};
[lo, hi] := minmax([9, 2, 7, 1, 8]);
print("min", lo, "max", hi);
pair := (10, "ok");
print(pair, type(pair));
```

**Output:**

```text
min 1 max 9
[10, "ok"] arr
```

**Ranges as values:** `0 to 3` is a value you can spread into a list. The `range(...)` builtin builds the same thing: `range(end)`, `range(start, end)`, or `range(start, end, step)` — end always excluded:

```vela
print([...(0 to 3)]);
print([...range(3)]);
print([...range(0, 10, 2)]);
```

**Output:**

```text
[0, 1, 2]
[0, 1, 2]
[0, 2, 4, 6, 8]
```

## D6. Fixed name, changeable contents — aliasing

This is the biggest `:=` misconception, so see it directly. `:=` locks the **name**, not the **contents**. Two names can point at the *same* array; changing it through one name is visible through the other. This is called **aliasing**:

```vela
xs := [1];
ys := xs;
push(ys, 2);
print(xs);
```

**Output:**

```text
[1, 2]
```

`ys := xs;` did not copy the list — both names point at one array. The same is true for maps, and for arrays passed into functions. When you want an independent copy, spread it (D5):

```vela
xs := [1, 2];
copy := [...xs];
push(copy, 3);
print(xs, copy);
```

**Output:**

```text
[1, 2] [1, 2, 3]
```

Rule of thumb: numbers, strings, and booleans behave like copies; arrays, maps, and sets are shared until you copy them. (The copy is *shallow* — lists inside the list are still shared.)

### Exercises — Part D

1. Count words with a map: given `words := ["a", "b", "a"];`, build a map of counts and print it. (Hint: `counts[w] ?? 0`.)
2. Given `xs := [5, 2, 8, 2, 9];`, print the sorted unique values, and the last three items using a slice.
3. Predict, then run: `a := [1]; b := a; push(b, 2); print(a);` — then fix it so `a` stays `[1]`.

<details>
<summary>Solutions — Part D</summary>

1.

```vela
words := ["a", "b", "a"];
counts := %{};
repeat w in words {
    counts[w] <- (counts[w] ?? 0) + 1;
}
print(counts);
```

**Output:**

```text
%{"a": 2, "b": 1}
```

2.

```vela
xs := [5, 2, 8, 2, 9];
print(sorted(unique(xs)));
print(xs[-3:]);
```

**Output:**

```text
[2, 5, 8, 9]
[8, 2, 9]
```

3. It prints `[1, 2]` (aliasing, D6). Copy with spread:

```vela
a := [1];
b := [...a];
push(b, 2);
print(a, b);
```

**Output:**

```text
[1] [1, 2]
```

</details>

---

# Part E — Modules and standard library

## E1. Import

`import "path" as Name;` loads another `.vel` file and puts its top-level names on `Name`, so you call them as `Name.fn(...)`:

```vela
import "std/math.vel" as M;
print(M.clamp(15, 0, 10));
```

**Output:**

```text
10
```

> **Where imports look.** The path is resolved, in order: relative to
> the **file doing the import**, then your **current working
> directory**, then each folder in the **`VELA_PATH`** environment
> variable (colon-separated, like `PATH`), and finally relative to the
> **folder containing the `vela` program**. That last step is how
> `import "std/math.vel"` works from your own project folder anywhere:
> the bundled `std/` sits beside the binary. A `std/` folder beside
> your own file shadows the bundled one. If an import fails, the error
> lists every place that was searched.

Two other import forms:

**Selective import** — bring in only the names you list, directly into scope:

```vela
import { upper } from "std/str.vel";
print(upper("vela"));
```

**Output:**

```text
VELA
```

**Bare import** — no `as`, all of the module's names land in your scope. Convenient, but names can collide with yours or with builtins, so prefer `as` or selective imports in bigger programs:

```vela
import "std/math.vel";
print(clamp(15, 0, 10));
```

**Output:**

```text
10
```

Modules are loaded once and cached by their resolved path, so importing the same file twice is cheap and shares its state. Circular imports (A imports B imports A) are an error.

**Your own module** is just a `.vel` file with functions in it. Two files, shown as plain text because they work as a pair:

```text
// mylib.vel
double(n) ==> n * 2;
```

```text
// main.vel  (same folder as mylib.vel)
import "mylib.vel" as Lib;
print(Lib.double(21));
```

Running `./vela main.vel` prints `42`. (Verified as a pair; it is not a single paste-and-run block like the others.)

## E2. What ships in `std/` — all 86 modules

Import as `import "std/<name>.vel" as X;` then call `X.fn(...)`. There
are 848 public functions across the 86 modules (including `std/ai.vel` and `std/tensor.vel`, Part N). This is the complete
list:

| Module | Functions |
|--------|-----------|
| `std/ai.vel` | abs_act, accuracy, adam, add, add_noise, apply_minmax, apply_recipe, apply_standardizer, attention_layer, backward, bag_of_words, batch_norm, batches, best_threshold, binary_cross_entropy, blobs, build_vocab, check_finite, checkpoint_info, circles, class_weights, classification_metrics, clip_act, clip_grad_norm, clip_grads, clone, concat_vars, confusion, constant, conv2d, cosine_schedule, count_params, cross_entropy, cross_validate, data_loader, dataset_from_function, dataset_from_lists, dataset_from_records, decode_ids, describe_data, detach, div, dropout, early_stopper, embedding, embedding_lookup, encode_tokens, eval_mode, exp_act, export_quantized, find_lr, fit_minmax, fit_recipe, fit_standardizer, flatten_layer, flip_images, folds, forward_no_grad, freeze, gather_rows, gelu, gelu_layer, generate_gpt, generate_text, grad, gradcheck, gru_layer, he, huber, is_variable, knn_predict, l2_penalty, layer, layer_norm, leaky_relu, linear, load, load_csv, load_json, load_jsonl, load_optimizer, load_pgm, load_ppm, load_quantized, load_state, load_text, load_weights, log_act, log_loss, log_softmax, lr_scheduler, lstm_layer, mae, matmul, max_pool2d, mean_all, mean_axis, mlp, moons, mse, mul, neg, oversample, pad_sequences, params_of, parse_csv, parse_csv_records, permute, power, predict, predict_model, probabilities, read_table, regression_metrics, relu, relu_layer, report, reshape, resume, rnn_layer, roc_auc, sample, save, save_weights, scaled_dot_product_attention, sequential, sgd, sigmoid, sigmoid_layer, silu, slice_axis, slice_rows, softmax, split_by_group, split_by_time, split_data, split_rows, sqrt_act, state_of, std_axis, stratified_split, sub, sum_all, sum_axis, summary, tanh_act, tanh_layer, text_dataset, tfidf, tiny_gpt, tokenize_words, train, train_batches, train_mode, train_model, trainable_params, transform_csv, transform_records, transformer_block, transpose, unfreeze, value, var_axis, variable, warmup_schedule, where_var, without_grad, xavier, zero_grad |
| `std/archive.vel` | create, create_bytes, extract, gunzip, gunzip_file, gzip, gzip_file, list, list_bytes, read_entry |
| `std/art.vel` | bar, blob, checker, ngon, pick_ink, ring, star |
| `std/bag.vel` | add, count_of, empty, remove, size, to_list |
| `std/cache.vel` | clear, get, get_or, has_key, keys_lru, make, put, size |
| `std/chart.vel` | bar, histogram, line, pie, save, scatter |
| `std/check.vel` | assert_contains, assert_eq, assert_false, assert_near, assert_nil, assert_not_eq, assert_throws, assert_true |
| `std/chunk.vel` | of, slide |
| `std/cli.vel` | help_text, parse, require |
| `std/complex.vel` | abs_c, add, arg, conj, div, equals, exp_c, from_polar, im, is_imaginary, is_real, log_c, magnitude, make, mul, neg, parse, pow_c, re, sqrt_c, sub, to_string |
| `std/compress.vel` | compress, decompress, is_compressed |
| `std/convert.vel` | to_bool, to_int, to_num, to_str |
| `std/counter.vel` | empty, get_count, inc, most_common, total |
| `std/cron.vel` | describe, is_valid, matches, next_after, next_n, parse |
| `std/csv.vel` | parse, parse_rows, read, read_rows, stringify, stringify_rows, write, write_rows |
| `std/date.vel` | add_days, add_months, day_of_year, days_in_month, diff_days, format, from_epoch, is_leap, iso, now_parts, parse_iso, to_epoch, today, weekday |
| `std/deque.vel` | clear, empty, from_list, get, is_empty, peek_back, peek_front, pop_back, pop_front, push_back, push_front, rotate, set, size, to_list |
| `std/diff.vel` | apply, lines, show |
| `std/duration.vel` | add, compare, days, format, hours, minutes, parse, seconds, sub, times, total_hours, total_minutes, total_seconds, weeks |
| `std/each.vel` | flat_map, keep, map_by, scan, sum_by, take_while, tally_by |
| `std/encode.vel` | base64_to_bytes, escape_html, from_base64, from_hex, from_json, hex_to_bytes, to_base64, to_hex, to_json, unescape_html |
| `std/env.vel` | argv, get, platform_name, set, working_dir |
| `std/find.vel` | find_first, find_first_or, includes, index_of |
| `std/fmt.vel` | bracket, map_line, num_pad, repeat_str |
| `std/fraction.vel` | abs_f, add, compare, denominator, div, equals, is_integer, is_zero, make, mul, neg, numerator, parse, pow_f, reciprocal, sub, to_float, to_num, to_string |
| `std/frame.vel` | add_column, column, columns, describe, drop, filter, from_columns, from_rows, group_count, group_sum, head, inner_join, rename, rows, select, shape, sort_by, tail, to_csv |
| `std/fs.vel` | copy, exists, is_dir, is_file, make_dir, read_lines, remove_tree, rename, stat, walk, write_lines |
| `std/geo.vel` | bearing, distance_km, geohash, ungeohash |
| `std/glob.vel` | find, matches |
| `std/graph.vel` | add_edge, add_node, add_undirected, bfs, components, dfs, dijkstra, distances, edge_count, empty, has_cycle, has_node, neighbors, neighbours, node_count, nodes, reachable, shortest_path, toposort, weight |
| `std/gui.vel` | window |
| `std/hash.vel` | hmac_sha256, matches, pbkdf2_sha256, random_bytes, sha256, sha256_file, token, uuid |
| `std/heap.vel` | clear, drain, from_list, is_empty, make_heap, make_max, make_min, peek_h, peek_priority, pop_h, push_h, size, to_list |
| `std/http.vel` | download, get, get_json, post, post_json, request |
| `std/i18n.vel` | catalog, direction, format_number, format_percent, has_translation, language_of, list_format, locales, ordinal, plural_category, translate |
| `std/markdown.vel` | escape_html, headings, inline_html, links, parse, slug, to_html, to_text |
| `std/docs.vel` | generate, index_page, module_page, parse_module, spec_page |
| `std/coverage.vel` | executable_lines, measure, report |
| `std/image.vel` | average_color, blur, brightness, contrast, crop, flip_h, flip_v, from_rows, get, grayscale, histogram, invert, make, parse, read, resize, rotate90, set, threshold, to_bmp, to_pgm, to_ppm, to_rows, write |
| `std/ini.vel` | get, get_bool, get_num, has_key, has_section, parse, sections, stringify |
| `std/io.vel` | append, exists, list, read, remove, write |
| `std/iter.vel` | enumerate_list, filter_map, fold, foreach |
| `std/json.vel` | parse, stringify, stringify_pretty |
| `std/list.vel` | chunks, drop, filter_list, flat, head, head_or, is_empty, last, last_or, len_list, map_list, rev, sorted_list, sum_list, tail, take, uniq, zip_lists |
| `std/log.vel` | debug, error, info, level, make, set_level, set_sink, to_file, warn |
| `std/logic.vel` | all_true, any_true, if_then, none_true |
| `std/map.vel` | get, has_key, invert, key_list, map_values, merge, omit, pick, put, remove, size_map, value_list |
| `std/math.vel` | abs_num, clamp, even, in_range, lerp, minmax, odd, round_to, sign |
| `std/memo.vel` | empty, get, get_or, has_key, set, size |
| `std/money.vel` | add, amount, compare, currency, format, is_money, is_zero, of, round, sub, times, zero |
| `std/net.vel` | accept, close, connect, listen, lookup, peer, port, ready, recv, recv_line, send, send_line, serve, udp_open, udp_recv, udp_send, websocket, ws_recv, ws_send, ws_send_binary |
| `std/pair.vel` | first, of, second, swap |
| `std/parallel.vel` | map, together |
| `std/path.vel` | basename, dirname, extension, join2 |
| `std/queue.vel` | empty, enqueue, front, is_empty, size, take_front |
| `std/rand.vel` | chance, int_between, pick, shuffle, unit |
| `std/range.vel` | ints, ints_by |
| `std/regex.vel` | escape, find, find_all, groups, matches, replace, split |
| `std/result.vel` | and_then, err, is_err, is_ok, map_ok, ok, unwrap, unwrap_or |
| `std/rng.vel` | from_state, make_rng |
| `std/semver.vel` | bump, compare, equals, is_valid, max_version, min_version, parse, satisfies, sort_versions, to_string |
| `std/set.vel` | add, common, from_list, has_item, new_set, remove, to_list, unite, without |
| `std/sort.vel` | asc, by_key, by_key_desc, desc, sorted_copy |
| `std/sqlite.vel` | close, exec, open, query |
| `std/stack.vel` | empty, is_empty, peek, pop_s, push_s, size |
| `std/stats.vel` | count, max_of, mean, median, min_of, mode, stdev, sum_sq, variance |
| `std/store.vel` | all, clear, close, delete, flush, get, has, keys, open, path, put, size |
| `std/str.vel` | chars_of, contains_str, ends, is_blank, join_with, lower, pad, pad_end, replace_all, starts, strip, upper |
| `std/stream.vel` | count_from, cycle, drop, each, enumerate, filter, fold, from_list, make, map, take, to_list, zip |
| `std/supervise.vel` | child, run, run_guarded, watch |
| `std/table.vel` | col, nrows, where_eq |
| `std/task.vel` | channel, done, pending, recv, result, run, send, spawn, yield |
| `std/template.vel` | names, render |
| `std/tensor.vel` | all_close, column, cosine, describe, diag, distance, is_square, l2_norm, normalize, normalize_rows, one_hot, shape_text, standardize, trace |
| `std/term.vel` | ask, bar, bold, choose, clear, confirm, dim, hide_cursor, key, move_to, paint, show_cursor, size, spin, table, underline |
| `std/test.vel` | clear, group, it, pending, run, run_and_exit |
| `std/text.vel` | count_char, lines, pad_left, pad_right, repeat_text, title_case, words |
| `std/time.vel` | now_sec, sleep_ms, sleep_sec |
| `std/unicode.vel` | count, graphemes, normalize, reverse, width |
| `std/toml.vel` | parse, stringify |
| `std/url.vel` | build, decode_component, encode_component, parse, query_map, query_text |
| `std/util.vel` | coalesce, default, identity, repeat_val |
| `std/validate.vel` | card, email, phone, url |
| `std/wav.vel` | channel, concat, duration, frames, gain, info, make, mix, mono, normalize, parse, peak, read, reverse, rms, silence, slice, to_bytes, tone, write |
| `std/web.vel` | body_json, escape, fill, form, json, links, not_found, query, redirect, reply, site, text_of, title |
| `std/yaml.vel` | parse, stringify |

Names starting with `_` inside a module are private plumbing: they
are not exported, so `X._helper` does not reach them. They may
change without notice — do not rely on them.

### The std contract: no silent wrong answers

Every std module file opens with a header documenting each function —
arguments, return value, what throws, and whether it changes what you
pass in. Read the header of a module before you rely on it; the rules
they all share are:

- **Bad input throws, with a message naming the function.** A number
  where text belongs, a negative or fractional count, reversed bounds
  (`clamp(x, 10, 0)`, `int_between(6, 1)`) — these are errors, never
  quietly rounded, clamped, or swapped into a plausible answer.
- **`nil` answers are deliberate and documented.** `convert.to_num`
  and `to_int` answer `nil` when a value has no numeric meaning (check
  before doing maths); `list.head`/`last` and `find.find_first`
  answer `nil` for "nothing there", with `head_or`/`last_or`/
  `find_first_or` taking a fallback for when `nil` is a real item.
- **Most functions return new values.** The mutating ones —
  `bag.add`, `cache.put`/`get_or`, `counter.inc`, `map.put`, `memo.set`, `queue.enqueue`,
  `set.add`/`remove`, `stack.push_s`/`pop_s` — say so in their
  headers. Careful with `queue.take_front`: it does *not* change your
  queue, it returns `[value, new_queue]`, and you must keep the new
  queue or you will take the same front forever.

Some behaviours worth knowing by name:

```vela
import "std/text.vel" as T;
import "std/fmt.vel" as F;
import "std/convert.vel" as Conv;
import "std/encode.vel" as Enc;
print(T.lines("a\r\nb"));
print(T.title_case("mary-jane watson"));
print(T.pad_left("7", 5, "ab"));
print(F.num_pad(-7, 5));
print(Conv.to_bool("false"), Conv.to_num(true));
print(Enc.from_hex(Enc.to_hex("Hi")));
```

**Output:**

```text
["a", "b"]
Mary-Jane Watson
abab7
-0007
false 1
Hi
```

That is: `lines` removes the `\r` from Windows CRLF endings;
`title_case` starts a word after a hyphen as well as after whitespace;
padding repeats a multi-character fill as a pattern cut to exactly
the requested width (`"abab7"` is exactly 5 characters — an empty or
`nil` fill throws instead of padding with nothing or `"nil"`);
`num_pad` keeps the minus sign in front of the zeros; `to_bool`
understands only recognized words (`"true"/"1"/"yes"/"on"` and
`"false"/"0"/"no"/"off"/""`) and throws on anything else instead of
calling every non-empty string true; and `from_hex` undoes `to_hex`.

More of the same honesty, in one breath: `json.stringify_pretty`
writes indented JSON for files humans read, and bad JSON or values
with no JSON form throw named errors instead of becoming `null`;
`bag` keys are typed, so the number `1` and the text `"1"` are
different items; `map.invert` throws if two values would land on the
same key instead of silently dropping one; `sort.desc` and
`sort.by_key_desc` are stable, so tied entries keep their original
order; `stats.variance` is population variance (divide by n);
`result` readers validate the shape, so a hand-made `%{ok: true}`
with no value throws instead of passing as a success; `io.read` on a
directory throws instead of looking like an empty file; and
`time.now_sec()` returns true **seconds** since the epoch (the
built-in `now()` is milliseconds — Part I).

Use `std/check.vel` to write small tests in Vela itself — a failed check throws with a message, a passed one is silent:

```vela
import "std/check.vel" as C;
C.assert_eq(2 + 2, 4);
print("checks ok");
```

**Output:**

```text
checks ok
```

### Running Vela's own test suites

The repository ships its regression suites in `audit-tests/`. Run
them from the repo root (so `std/...` imports resolve):

```bash
./vela audit-tests/audit_suite.vel            # regression checks in numbered sections
./vela audit-tests/std_all.vel                # behaviour checks, all 86 std modules
./vela audit-tests/scenarios_core.vel         # 7 real programs, 46 checks
./vela audit-tests/scenarios_text.vel         # 131 checks
./vela audit-tests/scenarios_collections.vel  # 194 checks
./vela audit-tests/scenarios_math.vel         # 113 checks
./vela audit-tests/scenarios_system.vel       # 82 checks
./vela audit-tests/scenarios_ai.vel           # 136 checks: tensors, autograd, training, checkpoints, layers
```

`audit_suite.vel` pins individual promises (things that once broke:
crashes and silent wrong answers). `std_all.vel` uses every std
module the way a real program would. The `scenarios_*.vel` files are
whole small programs — a shop, a receipt formatter, a grade report, a
file job — with exact expected outputs asserted, proving the features
work *combined*, not just one call at a time. A failure throws
`FAILED: <name>` and stops at the first broken promise; success
prints the check count. (`scenarios_system.vel` expects to run from
the repo root with no extra command-line arguments.)

---
# Part F — Errors

## F1. `try` / `catch` / `throw`

**What it is for:** handle a failure where you can do something about it, instead of letting it stop the program.

`throw value;` raises a value (usually a string message, but any value works). `catch e` binds it; bare `catch` ignores it:

```vela
try {
    throw "something went wrong";
} catch e {
    print("caught:", e);
}

try {
    print(1 / 0);
} catch {
    print("failed without binding the error");
}
```

**Output:**

```text
caught: something went wrong
failed without binding the error
```

Many builtins throw on invalid use (bad types, missing files, division by zero). Throwing from your own functions lets callers decide how to react:

```vela
safe_div(a, b) ==> {
    when b == 0 { throw "division by zero"; }
    -> a / b;
};
print(safe_div(10, 2));
try {
    print(safe_div(1, 0));
} catch e {
    print("caught:", e);
}
```

**Output:**

```text
5
caught: division by zero
```

When an error is *not* caught, Vela prints the line, the source, a caret (`^`) under the spot, then **What happened** and usually **How to fix** — read those two lines first; they name the rule you broke. Part K lists the common ones.

## F2. `assert` and `defer`

**`assert`** states "this must be true; if not, stop with my message." Use it for checks that should never fail if your code is right (tests, sanity checks), not for normal user input:

```vela
assert(2 + 2 == 4, "math broke");
assert 1 < 2, "ordering broke";
print("asserts ok");
```

**Output:**

```text
asserts ok
```

If the condition is false, the program errors with your message (`math broke`). Both spellings — `assert(cond, "msg");` and `assert cond, "msg";` — work; the message is optional.

**`defer`** schedules a statement to run when the current function returns — including when it returns early with `->`. Use it for cleanup and tracing so the "leaving" code cannot be forgotten on some path:

```vela
work() ==> {
    print("enter");
    defer print("leave");
    print("working");
    -> 7;
};
print(work());
```

**Output:**

```text
enter
working
leave
7
```

Note: `defer` at the top level of a file (outside any function) never runs — there is no function return to attach it to. Put defers inside functions.

### Exercises — Parts E and F

1. Import `std/math.vel` as `M` and print `M.clamp(-5, 0, 10)` and `M.even(4)`. (Run from the repo root — if you get `cannot open module`, you are in the wrong folder.)
2. Write `safe_div(a, b)` that returns `nil` instead of throwing when `b` is 0, using `try`/`catch` around `a / b`. Print `safe_div(10, 2)` and `safe_div(1, 0)`.
3. Add an `assert` that checks your `safe_div(10, 2)` really is `5`, then print `ok`.

<details>
<summary>Solutions — Parts E and F</summary>

1.

```vela
import "std/math.vel" as M;
print(M.clamp(-5, 0, 10), M.even(4));
```

**Output:**

```text
0 true
```

2.

```vela
safe_div(a, b) ==> {
    try {
        -> a / b;
    } catch {
        -> nil;
    }
};
print(safe_div(10, 2), safe_div(1, 0));
```

**Output:**

```text
5 nil
```

3.

```vela
safe_div(a, b) ==> {
    try {
        -> a / b;
    } catch {
        -> nil;
    }
};
assert(safe_div(10, 2) == 5, "safe_div broken");
print("ok");
```

**Output:**

```text
ok
```

</details>

---

# Part G — Records, enums, match (structured data)

## G1. Records and methods

**What it is for:** a value with named fields that belong together (a point, a user, a settings object) — stricter than a map: fields are declared up front, kinds are checked, and a misspelled field is an error instead of a silent `nil`.

```vela
record Point {
    x: num,
    y: num,
}

p := new Point{x: 3, y: 4};
print(p.x, p.y);
print(type(p), p is Point);
p.x <- 10;
print(p.x);
```

**Output:**

```text
3 4
Point true
10
```

**How to read this:**

1. `record Point { ... }` declares the shape, with a kind per field.
2. `new Point{x: 3, y: 4}` builds one value of that shape. A wrong kind (`x: "s"`) errors: `binding type mismatch: expected num, got str`.
3. `p.x` reads field `x`; `p.x <- 10;` updates it (contents can change even though `p` is fixed — D6 again).
4. `p.z` would error with `record 'Point' has no field 'z' (fields: x, y)` — the message lists the real fields.

**Methods** can be declared inside the record body. Inside a method, `self` is the record the method was called on:

```vela
record Point {
    x: num,
    y: num,
    dist() ==> sqrt(self.x ** 2 + self.y ** 2),
    add(other) ==> new Point{x: self.x + other.x, y: self.y + other.y},
}

p := new Point{x: 3, y: 4};
print(p.dist());
q := p.add(new Point{x: 1, y: 1});
print(q.x, q.y);
```

**Output:**

```text
5
4 5
```

Methods can also be attached later with `impl` (shown in G3), which is how you add behavior to a record defined elsewhere.

## G2. Enums and `match`

**Enums** define a fixed set of named variants — states, kinds, directions — where each variant may carry data (a *payload*). **`match`** picks a branch by pattern: the first pattern that fits the value runs, and patterns can bind names to the pieces inside.

```vela
enum Shape { Circle(r), Rect(w, h), Point }

area(s) ==> match s {
    Shape.Circle(r) => 3 * r * r,
    Shape.Rect(w, h) => w * h,
    Shape.Point => 0,
    _ => -1,
};

print(area(Shape.Circle(2)));
print(area(Shape.Rect(3, 4)));
print(area(Shape.Point));
print(Shape.Point is Shape);
```

**Output:**

```text
12
12
0
true
```

How to read it:

- `enum Shape { Circle(r), Rect(w, h), Point }` — three variants; `Circle` carries one value, `Rect` two, `Point` none.
- `Shape.Circle(2)` builds a value; `Shape.Point` needs no parentheses.
- Each `match` arm is `pattern => result`. `Shape.Circle(r)` both tests the variant **and** binds its payload to `r`.
- `_` matches anything — the catch-all. Arms are tried top to bottom.
- (`3 * r * r` is used instead of `PI * r * r` only so the output is a round number; `PI` exists — Part I.)

Plain variants without payloads work the same way, and patterns are not limited to enums — literals, guards (`name when condition`), lists, and maps all match:

```vela
enum Status { Ok, Warn, Error }

describe(s) ==> match s {
    Status.Ok => "all good",
    Status.Warn => "careful",
    Status.Error => "failed",
    _ => "unknown",
};
print(describe(Status.Ok), describe(Status.Error));

classify(v) ==> match v {
    0 => "zero",
    n when n < 0 => "negative",
    [x] => "singleton " + str(x),
    [h, ...t] => "list, head " + str(h) + ", rest " + str(len(t)),
    %{kind: "user", name: n} => "user:" + n,
    _ => "other",
};
print(classify(0));
print(classify(-5));
print(classify([42]));
print(classify([1, 2, 3]));
print(classify(%{kind: "user", name: "Ada"}));
```

**Output:**

```text
all good failed
zero
negative
singleton 42
list, head 1, rest 2
user:Ada
```

A **subjectless** `match` (no value after `match`) tests boolean conditions in order — a tidy multi-way `when` that returns a value:

```vela
score := 87;
grade := match {
    score >= 90 => "A",
    score >= 80 => "B",
    score >= 70 => "C",
    _ => "F",
};
print("score", score, "grade", grade);
```

**Output:**

```text
score 87 grade B
```

**What goes wrong:** if no arm matches and there is no `_`, `match` throws `no matching arm in match — add a final _ => ... arm`. Ending with `_` is cheap insurance while you are learning; drop it only when you are sure the arms cover everything and you *want* a loud error otherwise.

## G3. Traits and `impl` (basics)

A **trait** names a set of methods a type promises to provide. `impl Trait for Type { ... }` provides them, and Vela checks the promised methods exist. Plain `impl Type { ... }` just attaches methods to a record after the fact:

```vela
trait Show {
    show() : str,
}

record Point {
    x: num,
    y: num,
}

impl Show for Point {
    show() ==> "Point(${self.x}, ${self.y})",
}

impl Point {
    dist() ==> sqrt(self.x ** 2 + self.y ** 2),
}

p := new Point{x: 3, y: 4};
print(p.show());
print(p.dist());
```

**Output:**

```text
Point(3, 4)
5
```

That is the whole mechanism at beginner level: declare the promise (`trait`), keep it (`impl ... for ...`), call the method like any other. For day-to-day code, record methods (G1) and plain functions cover most needs; reach for traits when several record types should share one interface.

### Exercises — Part G

1. Declare `record Book { title: str, pages: num, }`, build one, and print a sentence with `${...}` using both fields.
2. Declare `enum Light { Red, Yellow, Green }` and a `match` function returning `stop` / `wait` / `go`. Print all three.
3. Extend the `Shape` example: add a `Square(side)` variant and its area arm, then print `area(Shape.Square(5))`.

<details>
<summary>Solutions — Part G</summary>

1.

```vela
record Book {
    title: str,
    pages: num,
}
b := new Book{title: "Vela Notes", pages: 120};
print("${b.title} has ${b.pages} pages");
```

**Output:**

```text
Vela Notes has 120 pages
```

2.

```vela
enum Light { Red, Yellow, Green }
action(l) ==> match l {
    Light.Red => "stop",
    Light.Yellow => "wait",
    Light.Green => "go",
    _ => "?",
};
print(action(Light.Red), action(Light.Yellow), action(Light.Green));
```

**Output:**

```text
stop wait go
```

3.

```vela
enum Shape { Circle(r), Rect(w, h), Square(side), Point }
area(s) ==> match s {
    Shape.Circle(r) => 3 * r * r,
    Shape.Rect(w, h) => w * h,
    Shape.Square(side) => side * side,
    Shape.Point => 0,
    _ => -1,
};
print(area(Shape.Square(5)));
```

**Output:**

```text
25
```

</details>

---

# Part H — Visual art (full drawing system)

Vela can **draw images** without a browser and without p5.js.
You build a picture in memory, then save it as a file (`.bmp` or `.ppm`) and open it on your computer.
This part needs Parts A–D (names, loops, functions, collections); H8 also uses the import from E1, so run from the repo root.

## H1. Mental model

Preferred **Vela-style** form — a `draw` block (indentation is for humans; it is not required):

```vela
draw 300 by 200 {
    paper(26, 26, 46);
    paint(233, 69, 96);
    no_edge();
    circle(150, 100, 80);
}
print(save_art("pic.bmp"));
```

**Output:**

```text
pic.bmp
```

(And a real `pic.bmp` file appears in the folder you ran from — open it to see a pink circle.)

What this means:

1. **`draw W by H { ... }`** — create a canvas of that size, then run the body.
2. **`paper(...)`** — paint the whole background (alias of `ground`).
3. **`paint(...)`** — set the fill color (alias of `ink`).
4. Shapes inside the block use the current style.
5. **`save_art`** after the block writes the file and returns its path. Drawing without saving produces no file and no visible result — always end with `save_art`.

You can still use `canvas(w, h)` + `ground` / `ink` if you prefer the older call style; they are the same system with different words. This tutorial uses `draw`/`paper`/`paint` in new examples and shows the aliases so example files make sense.

If you draw before any canvas/`draw`, you get: `no canvas — call canvas(width, height) first`.

**Coordinates:** `x` goes right, `y` goes down. `(0, 0)` is the **top-left** corner.

## H2. Creating and clearing

```vela
canvas(300, 200);
ground("#1a1a2e");
print(art_width(), art_height());
print(save_art("blank.bmp"));
```

**Output:**

```text
300 200
blank.bmp
```

Instead of a flat `ground`, `gradient("#000000", "#3333aa")` fills top → bottom and `gradient_h("#ff0000", "#0000ff")` fills left → right. Limits: each dimension must be between 1 and 8192.

## H3. Colors (kept simple)

Pick **one** style and stay consistent:

| Style | Example | Notes |
|-------|---------|--------|
| **RGB numbers** | `paint(233, 69, 96)` | Clearest for many people |
| **`rgb` helper** | `paint(rgb(233, 69, 96))` | Same values, as one color value (`rgba(r, g, b, a)` adds alpha) |
| **Hex string** | `paint("#e94560")` | Good when you copy from a design tool |
| **Gray** | `paper(32)` | Single number 0–255 |

Background and fill words:

| Word | Meaning |
|------|---------|
| `paper(...)` or `ground(...)` | Clear the whole canvas to that color |
| `paint(...)` or `ink(...)` | Set **fill** for the next shapes |
| `edge(...)` | Set **outline** color |
| `edge_w(n)` | Outline thickness in pixels |

```vela
draw 200 by 100 {
    paper(20, 20, 30);
    paint(233, 69, 96);
    edge(255, 255, 255);
    edge_w(2);
    circle(100, 50, 40);
}
print(save_art("dot.bmp"));
```

**Output:**

```text
dot.bmp
```

## H4. Fill and stroke switches

| Call | Effect |
|------|--------|
| `paint(color)` / `ink(color)` | Set fill color and **enable** fill |
| `edge(color)` | Set stroke color and **enable** stroke |
| `no_ink()` | Shapes will not fill interiors |
| `no_edge()` | Shapes will not draw outlines |

Calling `paint` again after `no_ink()` turns fill back on (same for `edge` after `no_edge()`), so you can switch styles mid-picture. Default style is usable after `canvas`, but art sketches usually set background and fill explicitly.

## H5. Shapes — what each one means

### Point — `dot(x, y)`

Puts a point at pixel `(x, y)`. Uses stroke (or fill if you only set ink). Thickness follows `edge_w`.

### Line — `line(x1, y1, x2, y2)`

Straight segment from first point to second. Uses **edge** color and `edge_w`.

### Rectangle — `box(x, y, w, h)`

Axis-aligned rectangle. `(x,y)` is the **top-left** corner. `w` and `h` are width and height.
Fill uses `ink` if fill is enabled; border uses `edge` if stroke is enabled.

### Circle — `circle(cx, cy, size)`

Center `(cx, cy)`. **`size` is the diameter** (not radius).

So `circle(100, 100, 50)` is 50 pixels **across** (radius 25).
This is a common mistake if you are used to APIs that take a radius — in Vela, size means full width of the circle.

### Ellipse — `ellipse(cx, cy, width, height)`

Center + full width and height of the bounding box.

### Triangle — `tri(x1,y1, x2,y2, x3,y3)`

Three corners. Can be filled and/or stroked.

### Polygon — `poly([[x,y], [x,y], ...])`

Three or more points; the outline connects the edges in order.

All of them together:

```vela
draw 200 by 120 {
    paper(16, 16, 24);
    paint(0, 210, 255);
    no_edge();
    box(10, 10, 50, 30);
    circle(110, 30, 40);
    ellipse(160, 90, 60, 30);
    paint(255, 200, 0);
    tri(20, 100, 60, 60, 90, 100);
    edge(255, 255, 255);
    edge_w(2);
    line(10, 110, 190, 110);
    dot(190, 10);
}
print(save_art("shapes.bmp"));
```

**Output:**

```text
shapes.bmp
```

## H6. Pixels and noise

`art_pixel(x, y, color)` sets one pixel; `art_get_pixel(x, y)` reads one back as `[r, g, b]`. `noise(x)` or `noise(x, y)` is deterministic smooth value noise in `[0, 1)` — same inputs, same value every run — good for textures and terrain-like patterns:

```vela
canvas(64, 64);
ground(0, 0, 0);
art_pixel(10, 10, "#ff0000");
print(art_get_pixel(10, 10));
n := noise(3.2, 4.5);
print(n);
print(save_art("pixel.bmp"));
```

**Output:**

```text
[255, 0, 0]
0.23537117111332717
pixel.bmp
```

## H7. Saving files

```vela
canvas(20, 20);
ground("#222222");
path := save_art("picture.bmp");
print(path);
```

**Output:**

```text
picture.bmp
```

| Path ending | Format | Notes |
|-------------|--------|--------|
| `.bmp` | Windows BMP | Best default — opens almost everywhere |
| `.ppm` | Portable Pixmap | Simple format; some tools prefer it |

**About PNG:** if you pass a name ending in `.png`, Vela still writes **BMP data** and returns a `.bmp` name. Real PNG encoding is not in v1. Prefer `.bmp` so the file extension matches the contents.

`save_art` returns the path string of the file it wrote.
The file appears in the **current working directory** (the folder where you ran `./vela`), unless you pass a full path.

## H8. Helpers in `std/art.vel`

Run from the repo root so the import resolves (E1). Remember to save at the end — the helpers only draw:

```vela
import "std/art.vel" as A;

canvas(200, 200);
ground("#0a0a12");
A.blob(100, 100, 40, "#e94560");
A.ring(100, 100, 80, "#ffffff", 2);
print(save_art("helpers.bmp"));
```

**Output:**

```text
helpers.bmp
```

Also available: `A.ngon(cx, cy, r, sides, rotation)`, `A.star(cx, cy, r_outer, r_inner, points)`, `A.checker(cell, color0, color1)`, `A.bar(x, width, height, color)`, and `A.pick_ink(...)` for choosing colors.

## H9. Generative pattern (how control flow + art combine)

```vela
canvas(400, 400);
ground("#050505");
no_edge();
ink("#00d2ff");
a <- 0;
repeat i from 0 through 150 {
    x := 200 + cos(a) * (i * 0.8);
    y := 200 + sin(a) * (i * 0.8);
    circle(x, y, 5);
    a <- a + 0.2;
}
print(save_art("spiral.bmp"));
```

**Output:**

```text
spiral.bmp
```

Here **ordinary Vela** (`repeat`, `<-`, `cos`/`sin` from Part I's math builtins) drives drawing. That is the intended style — not a hidden "draw loop" like p5's `draw()`.

## H10. Art checklist

1. Start with `draw W by H { ... }` **or** `canvas(w, h)` before any shape
2. `paper`/`ground` or `gradient` so the background is intentional
3. Set `paint`/`ink`, `edge`, `no_ink` / `no_edge` before each kind of shape
4. Remember **circle size = diameter**
5. `save_art("name.bmp")` at the end — no save, no file
6. Open the **`.bmp`** (or `.ppm`) on your computer

### Exercises — Part H

1. Draw a checkerboard: 200×200 canvas, `repeat` over rows and columns, `box` each cell, alternating two colors with `(row + col) % 2`. Save as `checker.bmp`.
2. Change the H9 spiral: make the circles grow (`circle(x, y, 2 + i * 0.05)`) and save under a new name. Predict before opening it: where will the biggest circles be?

<details>
<summary>Solutions — Part H</summary>

1.

```vela
canvas(200, 200);
paper(255, 255, 255);
no_edge();
repeat row from 0 through 7 {
    repeat col from 0 through 7 {
        when (row + col) % 2 == 0 {
            paint(30, 30, 40);
            box(col * 25, row * 25, 25, 25);
        }
    }
}
print(save_art("checker.bmp"));
```

**Output:**

```text
checker.bmp
```

2. The biggest circles are at the outside of the spiral, because `i` (and so the size) grows as the spiral winds outward:

```vela
canvas(400, 400);
ground("#050505");
no_edge();
ink("#00d2ff");
a <- 0;
repeat i from 0 through 150 {
    x := 200 + cos(a) * (i * 0.8);
    y := 200 + sin(a) * (i * 0.8);
    circle(x, y, 2 + i * 0.05);
    a <- a + 0.2;
}
print(save_art("spiral_growing.bmp"));
```

**Output:**

```text
spiral_growing.bmp
```

</details>

---

# Part I — Built-in functions (complete reference)

These are always available without `import`. This is the complete list; the signature notes under each group cover the ones beginners ask about. Wrong argument kinds produce a runtime error naming what was expected.

### Console and program

`print`, `say`, `eprint`, `readline`, `ask`, `exit`, `args`, `platform`, `cwd`, `chdir`, `sleep`, `now`, `getenv`, `setenv`, `run`, `cpu_time`, `mem_usage`, `stack_trace`, `call_depth`, `set_max_depth`

- `ask("prompt")` / `readline("prompt")` → the typed line as a string, or `nil` at end of input (A6).
- `args()` → list of command-line arguments after the file name. Once
  the file is named, everything after it is yours — even flags:
  `./vela prog.vel --help` gives `["--help"]`, it does not print the
  interpreter's help. Interpreter flags go before the file
  (`./vela --no-vm prog.vel`), or use `--` before the file
  (`./vela -- prog.vel --help`).
- `exit()` ends the program; `sleep(seconds)` pauses; `now()` is the current time in **milliseconds** since the epoch. For seconds, import `std/time.vel` and call `now_sec()` (E2).

### Types and conversion

`type`, `str`, `num`, `try_num`, `bool`

- `type(x)` → exact kind string (A5). `try_num(text)` → number or `nil`; `num(text)` throws on bad input. `bool(x)` → truthiness (A7).

### Math

`abs`, `floor`, `ceil`, `round`, `sign`, `sqrt`, `pow`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `log`, `log2`, `log10`, `exp`, `min`, `max`, `gcd`, `lcm`, `is_prime`, `random`

Constants: `PI`, `E`, `TAU`, `INF`.

- Trig functions take radians. `atan2(y, x)` is the two-argument arctangent.
- `random()` takes **no arguments** and returns a number in `[0, 1)`. For a whole number under `n`, use `floor(random() * n)`; for a range, `std/rand.vel` has `int_between`.

```vela
print(PI, E, TAU, INF);
print(abs(-3), floor(2.7), ceil(2.1), sqrt(16), pow(2, 10));
r := random();
print(r >= 0 and r < 1);
```

**Output:**

```text
3.141592653589793 2.718281828459045 6.283185307179586 inf
3 2 3 4 1024
true
```

### Strings

`len` (also arrays/maps/sets), `upper`/`to_upper`, `lower`/`to_lower`, `trim`, `split`, `join`, `contains`, `starts_with`, `ends_with`, `index_of`, `replace`, `substr`, `chars`, `pad_left`, `pad_right`, `hex_encode`, `base64_encode`, `concat`, `reverse` (also arrays)

- `split(text, sep)` → list; `join(list, sep)` → string. `substr(text, start, length)`. `concat(a, b)` joins two lists into a new list.

```vela
print(concat([1, 2], [3]), base64_encode("hi"), hex_encode("hi"));
```

**Output:**

```text
[1, 2, 3] aGk= 6869
```

### Collections

`push`, `pop`, `map`, `filter`, `reduce`, `sum`, `sorted`, `reverse`, `unique`, `flatten`, `zip`, `enumerate`, `chunks`, `windows`, `partition`, `group_by`, `all`, `any`, `find`, `range`, `keys`, `values`, `has`

- `map(xs, fn)`, `filter(xs, fn)`, `all(xs, fn)`, `any(xs, fn)`, `find(xs, fn)` take a lambda (C5); `reduce(xs, fn, seed)` folds with a starting value.
- `sorted(xs)` or `sorted(xs, compare_fn)` (C5). `range(end)`, `range(start, end)`, `range(start, end, step)` (D5).
- `keys(map)` / `values(map)` come back in sorted key order (D2); `has(map, key)` tests presence.

### Sets

`set`, `set_add`, `set_remove`, `set_has`, `set_union`, `set_intersect`, `set_difference`, `union`, `intersect`, `difference`

- The short names are aliases of the `set_...` forms (D3). `set(list)` builds a set from a list.

### Files and process

`read_file`, `write_file`, `append_file`, `file_exists`, `remove_file`, `list_dir`, `run`

```vela
write_file("notes.txt", "hello from vela");
print(file_exists("notes.txt"));
print(read_file("notes.txt"));
print(remove_file("notes.txt"));
```

**Output:**

```text
true
hello from vela
true
```

(File paths are relative to where you ran `./vela`, like `save_art` output.)

### JSON and regex

`json_parse`, `json_stringify`, `re_match`, `re_find_all`, `re_replace`

- Regex functions take the **pattern first**: `re_match(pattern, text)` → bool, `re_find_all(pattern, text)` → list of matches, `re_replace(pattern, text, replacement)` → new string. The engine is linear-time (it can never hang, even on evil patterns), and `re_groups(pattern, text)` returns capture groups. See `std/regex.vel` and example 94.

```vela
print(json_stringify(%{a: 1}));
print(json_parse("{\"a\": 1}"));
print(re_match("\\d+", "ab12cd"));
print(re_find_all("\\w+", "one two 3"));
print(re_replace("\\s+", "a  b   c", "-"));
```

**Output:**

```text
{"a":1}
%{"a": 1}
true
["one", "two", "3"]
a-b-c
```

### Art

`canvas`, `ground`, `paper`, `gradient`, `gradient_h`, `ink`, `paint`, `edge`, `edge_w`, `no_ink`, `no_edge`, `dot`, `line`, `box`, `circle`, `ellipse`, `tri`, `poly`, `noise`, `art_pixel`, `art_get_pixel`, `art_width`, `art_height`, `save_art`, `rgb`, `rgba`

(Part H teaches these; `paper`/`paint` are aliases of `ground`/`ink`.)

---

# Part J — REPL

Run `./vela` with no file (from the repo root if you want `std/` imports to resolve). Expressions echo their value; statements like `x := 41` print nothing; `;` is optional here. Bindings persist across lines:

```text
$ ./vela
Vela REPL. Type .help for commands, 'exit' to leave.
vela> 1 + 2
3
vela> x := 41
vela> x + 1
42
vela> .vars
  x = 41
vela> .type [1, 2]
arr
vela> .load examples/01_hello.vel
Welcome to Vela!
Two values: 42 true
vela> .clear
vela> exit
```

Commands: `.help`, `.vars` (list your bindings), `.type <expr>`, `.load <file>` (run a file in this session), `.clear` (reset state). Both `exit` and `quit` leave. Multi-line input: while braces or a string are still open, the prompt changes to `...>` and continues until the block is finished.

---

# Part K — Common errors (and what they mean)

Most errors print the line, the source, a caret (`^`), **What happened**, and **How to fix**. The messages below are quoted exactly (the name in quotes will be yours):

| Message | Cause | Fix |
|---------|-------|-----|
| `undefined variable 'nope' — create it first with := (fixed) or <- (changeable)` | Using a name that was never created (or a typo) | Check spelling; create it with `:=` or `<-` first |
| `cannot use := on 'x' again — name already exists in this scope as immutable` | Second `:=` in same scope — also what you get for `print := 1;` | Use `<-` if it must change, or pick a new name; builtins cannot be rebound |
| `cannot change 'x' — it was created with := (immutable)` | `<-` on a fixed name | Create it with `<-` from the start |
| `function 'add' expects 2 arguments, got 1` | Wrong number of arguments | Count against the parameters; defaults may be skipped |
| `array index out of bounds (valid indices are 0 .. length-1, or negative from the end)` | Index past either end | Last item is `len(xs) - 1`, or use `xs[-1]` |
| `pop from empty array` | `pop` with nothing left | Guard with `when len(xs) > 0` |
| `cannot open module 'std/math.vel'` | Import path not found | Run from the repo root, or put `std/` next to your file (E1) |
| `cannot use '+' with nil — check try_num(...) or make sure both sides have values` | Math on a failed `try_num` / missing map value | Check `== nil` first, or use `?? fallback` |
| `division by zero` | `/` or `%` with 0 on the right | Guard with `when b != 0`, or `try`/`catch` (F1) |
| `operator '<' expects two numbers or two strings (got num and str)` | Ordering different kinds | Convert with `try_num`/`num` and check `nil` first |
| `unknown type 'banana' in 'is' check` | Typo'd kind name after `is` | Valid names are listed in A5 |
| `no matching arm in match — add a final _ => ... arm to cover remaining cases` | No pattern fit, no catch-all | Add a final `_ => ...` arm (G2) |
| `record 'Point' has no field 'z' (fields: x, y)` | Misspelled/unknown record field | Check against the listed fields (G1) |
| `binding type mismatch: expected num, got str` | Wrong kind for a typed field/parameter | Pass the declared kind, or convert |
| `no canvas — call canvas(width, height) first` | Shape before `draw`/`canvas` | Start with `draw W by H { ... }` or `canvas(w, h)` |
| `when needs a condition before '{'` | `when { }` | Write `when cond { }` |
| `expected a value here ... but got 'from'` | Keyword used as a name (also `for`, which is not a loop) | Rename the parameter/variable; use `repeat` to loop |
| `expected ';' after expression` | Missing `;` in a file | End every statement with `;` (REPL excepted) |
| `'stop'/'bail' only works inside a loop or repeat` | `stop`/`next` outside a loop | Only inside `loop` / `repeat` / `until`. Note: this one prints **without** a line or caret |

---

# Part L — Putting it together, and how to practice

One small program using most of the tutorial — input, a function, a loop, a collection, and safe number conversion. It asks for scores until you type `done` (or input ends), then reports:

```vela
average(xs) ==> {
    when len(xs) == 0 { -> nil; }
    -> sum(xs) / len(xs);
};

scores := [];
loop {
    line := ask("Score (done to finish): ");
    when line == nil or line == "done" { stop; }
    n := try_num(line);
    when n == nil {
        print("not a number, skipped");
    }
    else {
        push(scores, n);
    }
}
avg := average(scores);
when avg == nil {
    print("no scores");
}
else {
    print("scores: ${scores}");
    print("average: ${avg}");
}
```

**Sample session** (you type `10`, `20`, `oops`, `done`):

```text
Score (done to finish): 10
Score (done to finish): 20
Score (done to finish): oops
not a number, skipped
Score (done to finish): done
scores: [10, 20]
average: 15
```

Then, in order if you can:

1. **Bindings** — Re-read Part A until `:=` / `<-` feels natural. Write five lines that only use names and `print`.
2. **Decisions and loops** — Redo the Part B exercises without looking at the solutions.
3. **Functions** — Write `double` and `sum_list` from memory, then a closure of your own.
4. **Examples folder** — Run the numbered files in `examples/` in order (01–65, then art 70–80, AI 81–93, then 94–129; no 66–69, no 112), from the repo root. Each one is a short, runnable demo of a feature from this tutorial.
5. **Audit** — Run `examples/45_full_language_audit.vel` to see the language check itself.
6. **Art** — Change colors and sizes in `examples/70_art_hello.vel` … `80_art_clean_style.vel` and open the BMP files.
7. **Tests** — Import `std/check.vel` and `assert_eq` your own functions (E2).

When something fails, read **What happened** and **How to fix** under the caret (`^`). The message usually names the rule (binding, canvas, nil math, keyword, …), and Part K translates the common ones.

---

# Part N — AI: tensors and training neural nets

Vela can build and train real AI, PyTorch-style, in Vela syntax.
Two pieces: the native **tensor** (fast number blocks, like NumPy
arrays) and **`std/ai.vel`** (autograd, layers, losses, optimizers,
datasets). This part builds up to training a neural net.

## N1. Tensors are shape + numbers

```vela
x := tensor([[1, 2], [3, 4]]);
print(shape(x));                 // [2, 2]
print(x + 10);                   // tensor([[11, 12], [13, 14]])
print(x + tensor([100, 200]));   // tensor([[101, 202], [103, 204]]) — row broadcasts
print(x @ tensor([[1], [1]]));   // tensor([[3], [7]]) — @ is matmul
print(mean(x), sum(x));          // 2.5 10
print(transpose(x));             // tensor([[1, 3], [2, 4]])
print(x[0], x[1][0]);            // tensor([1, 2]) 3
```

Rules that save you: shapes must agree or broadcast (a dimension of
1 stretches); when they cannot, the error shows **both shapes** and
how to fix the call. `zeros([2, 3])`, `ones(...)`, `randn([32, 10])`
(with `set_seed(42)` first for reproducible randomness),
`reshape`, `softmax`, `relu`, `sigmoid` are all built in.
`std/tensor.vel` adds `describe`, `normalize`, `standardize`,
`one_hot`, `cosine`, and friends.

## N2. Variables remember: autograd

A **variable** is a tensor plus a memory of how it was made.
`AI.backward(loss)` fills every variable's `grad` with "how much
would the loss change if this number moved" — the same idea
PyTorch uses, and the reason training works at all.

```vela
import "std/ai.vel" as AI;

w := AI.variable([[2.0]]);
loss := AI.mse(AI.matmul(AI.constant(tensor([[3.0]])), w), tensor([[10.0]]));
AI.backward(loss);
print("loss:", loss.value);      // tensor(16)
print("grad:", w.grad);          // tensor([[-24]]) — increase w, loss falls
```

## N3. Train your first neural net (XOR)

XOR — answer 1 exactly when the inputs differ — cannot be solved
by one straight line. A small MLP with a hidden layer learns it:

```vela
import "std/ai.vel" as AI;

set_seed(42);
model := AI.mlp([2, 16, 2]);
x := tensor([[0, 0], [0, 1], [1, 0], [1, 1]]);
y := [0, 1, 1, 0];
params := AI.params_of(model);
opt := AI.adam(params, 0.05);
loss_fn() ==> AI.cross_entropy(model.forward(AI.constant(x)), y);
history := AI.train(300, loss_fn, opt, params, 0);
print("loss fell:", history[0] > history[len(history) - 1]);   // true
logits := model.forward(AI.constant(x)).value;
print("predictions:", AI.predict(logits));                      // [0, 1, 1, 0]
print("accuracy:", AI.accuracy(logits, y));                     // 1
```

The training loop inside `AI.train` is the PyTorch loop in Vela
words: zero the grads, forward, loss, `AI.backward`, `opt.step()`
— repeat. Write it by hand once (example `83_ai_moons.vel` does,
with mini-batches) so the magic becomes mechanics.

## N4. Real workflow: data, split, judge honestly

`AI.blobs`, `AI.moons`, and `AI.circles` make labelled data;
`AI.split_data` holds back a test set the model never trains on;
`AI.batches` shuffles mini-batches; `AI.accuracy` and
`AI.confusion` judge the result. Always judge on held-out data —
training accuracy alone proves memorization, not learning.
Examples: `83_ai_moons.vel` (100% held-out), `84_ai_regression.vel`
(recovers `y = 3x - 2`), `85_ai_digits.vel` (reads noisy 5×5 digit
pictures).

## N5. Devices: cpu and gpu

Every tensor lives on a device: `tensor([[1]], "cpu")` (the
default) or `"gpu"`. Build a model with `AI.mlp([2, 16, 2], "gpu")`
and feed it GPU tensors and the same graph runs on the GPU
backend (OpenCL, loaded at runtime). `gpu_available()` and
`gpu_info()` report what actually answered; with no GPU driver,
asking for `"gpu"` is a clean error with guidance — Vela never
pretends the CPU is a GPU. Honest status: the GPU backend is
implemented but not yet verified on GPU hardware; CPU training is
fully verified (gradients checked against finite differences,
`AI.gradcheck`).


## N6. Train on YOUR OWN data — CSV, JSON, anything

Your data does not need to look like the examples. Point a loader
at your file and name the label column; Vela encodes word columns
as one-hot features, fills missing numbers with the column median
(and counts them), and remembers the encoding so tomorrow's data
is transformed identically:

```vela
import "std/ai.vel" as AI;
set_seed(7);
data := AI.load_csv("examples/data/flowers.csv", "species");
print(data.feature_names, data.label_names);
split := AI.stratified_split(data.x, data.y, 0.8);
scaler := AI.fit_standardizer(split.x_train);
x_train := AI.apply_standardizer(split.x_train, scaler);
x_test := AI.apply_standardizer(split.x_test, scaler);
model := AI.mlp([4, 24, 3]);
params := AI.params_of(model);
opt := AI.adam(params, 0.01);
history := AI.train(250, () ==> AI.cross_entropy(
    model.forward(AI.constant(x_train)), split.y_train), opt, params, 0);
print("test accuracy:",
      AI.accuracy(AI.predict_model(model, x_test), split.y_test));
```

Other shapes of "your data": `AI.load_json` / `AI.load_jsonl`
(records), `AI.dataset_from_records`, `AI.dataset_from_lists`,
`AI.dataset_from_function(n, make_example)` for data your own
code generates (a simulation, a game, a sensor), `AI.load_pgm` /
`AI.load_ppm` for simple images, and `AI.transform_csv(data, text)`
to encode new rows with the training plan (unseen categories are
counted, unseen labels throw). Standardize with training
statistics only — `fit_standardizer` on train, `apply_standardizer`
on everything else — or the test set leaks into training.
Example: `86_ai_csv_train.vel`, `90_ai_data_formats.vel`.

## N7. Save the brain, load the brain

Training is only useful if the weights survive the program:

```vela
import "std/ai.vel" as AI;
set_seed(1);
model := AI.mlp([2, 8, 2]);
params := AI.params_of(model);
opt := AI.adam(params, 0.05);
x := tensor([[0, 0], [0, 1], [1, 0], [1, 1]]);
y := [0, 1, 1, 0];
history := AI.train(60, () ==> AI.cross_entropy(
    model.forward(AI.constant(x)), y), opt, params, 0);
AI.save(model, "brain.vela-model", opt, %{"epoch": 60});
loaded := AI.load("brain.vela-model");
print("identical:", AI.predict_model(model, x) ==
      AI.predict_model(loaded, x));
```

A `.vela-model` file is readable JSON: architecture, every weight
(readable values plus an exact encoding, so loading restores the
last bit — predictions are identical, not approximately), your
metadata, and optimizer state when you pass the optimizer.
`AI.load_weights(model, path)` loads into a model you built
(shape mismatches throw naming both shapes, changing nothing),
`AI.load_optimizer(opt, path)` resumes Adam/SGD where it stopped,
`AI.checkpoint_info(path)` inspects without building, and a
corrupt or edited file is caught by checksum before anything
loads. Examples: `86_ai_csv_train.vel` then
`87_ai_load_predict.vel` (a separate program that never trains).

## N8. Train on a .txt file and generate text

```vela
import "std/ai.vel" as AI;
set_seed(3);
text := AI.load_text("examples/data/sail.txt");
data := AI.text_dataset(text, 8, "char");
model := AI.mlp([shape(data.x)[1], 64, len(data.vocab)]);
params := AI.params_of(model);
opt := AI.adam(params, 0.01);
history := AI.train(250, () ==> AI.cross_entropy(
    model.forward(AI.constant(data.x)), data.y), opt, params, 0);
print(AI.generate_text(model, "vela sai", data, 40));
```

`text_dataset` makes next-token windows at `"char"` or `"word"`
level; `AI.tokenize_words`, `AI.build_vocab`, `AI.encode_tokens`,
`AI.decode_ids`, and `AI.bag_of_words` (text classification) are
the pieces underneath. For attention instead of one-hot windows,
`AI.tiny_gpt(vocab, dim, heads, blocks, context)` is a real small
GPT — token + position embeddings, transformer blocks, vocabulary
head — trained and sampled in `92_ai_tiny_gpt.vel`
(`AI.generate_gpt(model, seed_ids, count, temperature, top_k)`).

## N9. AI inside a simulation or game

A trained model is just a function from numbers to numbers, so it
can live inside any loop: predict physics, pick an action, score
candidates. Example `89_ai_simulation.vel` generates cannon shots
from a physics simulation (`dataset_from_function`), trains a
model to predict landing distance, then puts the model **inside**
the simulation choosing the angle that hits a target — and checks
its choice against the real physics. The pattern is always:
generate or collect examples → train → `AI.predict_model` in the
loop (eval mode + no-grad handled for you) → verify against the
real thing.

## N10. Bigger architectures and training tools

Layers: `AI.conv2d` + `AI.max_pool2d` + `AI.flatten_layer` for
images (`91_ai_conv.vel`), `AI.embedding` for tokens,
`AI.attention_layer` / `AI.transformer_block`, `AI.rnn_layer` /
`AI.gru_layer` for sequences, `AI.dropout`, `AI.batch_norm`,
`AI.layer_norm` with `AI.train_mode` / `AI.eval_mode` (forgetting
eval mode is the classic random-predictions bug;
`AI.predict_model` handles it). Custom layers:
`AI.layer(params, forward_fn)`. Control gradients with
`AI.detach`, `AI.without_grad`, `AI.freeze` / `AI.unfreeze`
(transfer learning), `AI.clip_grad_norm`. Train longer with
`AI.lr_scheduler` (warmup + cosine/step/linear), weight decay in
`AI.adam(params, lr, weight_decay)`, `AI.early_stopper`,
`AI.data_loader`, augmentation (`AI.add_noise`,
`AI.flip_images`), losses (`AI.binary_cross_entropy`, `AI.huber`,
`AI.mae`, label smoothing / class weights / ignore in
`AI.cross_entropy`), and honest metrics
(`AI.classification_metrics` precision/recall/F1,
`AI.roc_auc`, `AI.regression_metrics` MAE/RMSE/R²).
`AI.summary(model)` prints the architecture before you train.
Example: `93_ai_training_tools.vel`.

## N11. What AI in Vela can and cannot do yet

Can: tensors/autograd, MLP/CNN/embedding/attention/transformer/
tiny-GPT/RNN/GRU training on CPU, own-data loaders, exact
checkpoints, the full training ecosystem above — all
finite-difference checked and scenario-tested. Cannot yet: GPU
execution is implemented (OpenCL) but **unverified on GPU
hardware**; tensors are float64 only (no float32/int/bool dtypes,
no mixed precision); conv is stride-1/no-padding; no LSTM,
distributed training, or export to other runtimes; very large
models will be slow in an interpreter — Vela AI is for learning,
prototyping, and embedding small brains in programs, honestly
scoped.

### Exercises — Part N

1. Make `tensor([[1, 2], [3, 4]])` and print its row means with
   `mean(x, 1)`. (Answer: `tensor([1.5, 3.5])`.)
2. Change the XOR net to `AI.mlp([2, 4, 2])` and train 500 epochs.
   Does it still reach accuracy 1?
3. Train on `AI.circles(300, 0.05)` with a train/test split and
   print the confusion matrix. Which class is harder?

---

# Part L2 — Borrowing C that calls you back (v1.7.0)

`borrow` (example 114) calls native libraries through signatures you
write. Since v1.7.0 a signature can also describe a **callback** — C
calling your Vela function — and a **shape**, a C struct passed by
value. The classic pair is libc `qsort` and `div` (example 127):

```vela
borrow "c" as C {
    qsort(base: arr<int>, count: int, size: int,
          compare: fn(*int, *int): int32): void;
    div(numer: int32, denom: int32): shape { quot: int32, rem: int32 };
}
nums <- [5, 2, 9, 1];
C.qsort(nums, len(nums), 8, (a, b) ==> a - b);
print(nums);            // [1, 2, 5, 9]
print(C.div(17, 5));    // %{"quot": 3, "rem": 2}
```

- `arr<int>` is copied into C and copied back out, so `qsort`'s
  writes land in your list.
- `fn(*int, *int): int32` means C passes addresses of ints; your
  function receives the values and answers a C `int`.
- `int32` is C `int`, range-checked: `3000000000` is an error, never
  a silent wrap. `int` stays the 64-bit integer.
- A `shape` is at most 16 bytes of `num`/`int`/`int32` fields, passed
  and answered as an ordinary map. Missing or extra fields throw.
- If your callback throws, the error is kept and re-thrown to you
  after the C call returns — C frames cannot unwind. A callback only
  lives during the borrowed call, on the calling thread.

Two smaller v1.7.0 promises worth knowing: a rich annotation guards
later mutation (`scores: arr<num> := [10]; push(scores, "x");`
throws), and reading a member a module does not export throws with a
did-you-mean (`Heap.make` suggests `make_heap`) — write `Heap?.make`
when you mean "nil if absent". Regex `\w` is Unicode now, and
`vela check` reasons about contract intervals (relational `needs`,
named arguments, defaults) without warning on sound code.

# Part M — Related files

| File | Role |
|------|------|
| `TUTORIAL.md` | This full tutorial |
| `README.md` | Short start + map of the project |
| `explain.md` | Narrative language notes |
| `SPEC.md` | Working behavior specification |
| `ROADMAP.md` | What is done vs later |
| `examples/` | Runnable programs (01–65, art 70–80, AI 81–93, 94–129, plus `utils_mod.vel`) |
| `std/` | The 86 standard modules (E2) |

Vela is large; you do not need every builtin on day one. Master **names, control flow, functions, collections, and errors** first — then art and `std/` become tools on top of the same rules.
