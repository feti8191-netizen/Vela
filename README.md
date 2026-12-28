# Vela

<p align="center"><img src="Vela.png" alt="Vela logo" width="220"></p>

**Vela** is an interpreted, dynamically-typed, general-purpose programming
language with its own readable syntax — not a Python clone. Fixed names are
created with `:=`, changeable names with `<-`, functions are declared with
`==>`, and conditionals read as `when … { … } else { … }`. It ships as a
C++17 bytecode VM and tree-walking interpreter (`vela.cpp` including
the logical section modules under `src/`)
with a REPL, 128
numbered example programs, 86 standard-library modules written in Vela
itself, a built-in drawing system that saves pictures as BMP/PPM files,
and native tensors with an AI library (`std/ai.vel`) for building and
training neural nets.

Version **1.10.0** means the language below is implemented and exercised by
the examples; it does not mean a frozen spec or a package ecosystem — see
[Honest limits](#honest-limits) and [ROADMAP.md](ROADMAP.md).

## Quickstart

### Prerequisites

- A **C++17 compiler** (`g++` or `clang++`) and **`make`**.
- **Linux or macOS.** The interpreter uses POSIX APIs, so it does not build
  natively on Windows yet — on Windows, build and run it inside **WSL**.
- No other dependencies and no installer: the binary stays in the
  repository folder and you run it as `./vela` (`./vela pkg` fetches
  packages into `packages/`; there is no central registry yet).

### Clone, build, run

```bash
git clone https://github.com/feti8191-netizen/Vela.git
cd Vela
make                            # builds ./vela; single file, can take a minute, prints nothing while compiling
./vela examples/01_hello.vel    # run an example
./vela                          # start the REPL (type .help, leave with exit)
```

`./vela examples/01_hello.vel` prints exactly:

```text
Welcome to Vela!
Two values: 42 true
```

`make clean` removes the binary.

### Your first program

Save this as `hello.vel` **in the repository folder** (the reason is under
[Modules](#modules-and-the-standard-library) below), then run
`./vela hello.vel`:

```vela
name := "Vela";          // := creates a fixed name; statements end with ;
count <- 0;              // <- creates a changeable name
count <- count + 1;      // <- also updates a changeable name
print(name, count);      // prints: Vela 1
print("${name} count is ${count}");   // ${...} interpolates; prints: Vela count is 1
```

Source files use the `.vel` extension, are UTF-8 text, end every statement
with `;`, use `{ }` blocks, `//` comments, and double-quoted strings
(`'hi'` and `#` comments are syntax errors).

## Core rules

1. A name is created **once**, by `:=` (fixed) or `<-` (changeable). `<-`
   also updates a changeable name. Re-creating a name, or updating a `:=`
   name, is an error.
2. **`when`** always needs a condition before `{`: `when x > 0 { … }`.
   There is no bare `when { … }`.
3. **`stop` / `next`** (aliases `bail` / `skip`) only work directly inside
   `loop` / `repeat` / `until` — not inside a function that is merely
   called from a loop, and not inside `when` / `unless`.
4. **`and` / `or` / `not`** work like `&&` / `||` / `!`, they
   short-circuit, and they always produce `true` / `false` — never one of
   the operands. So `1 and 2` is `true`, not `2`.
5. **User input to math:** `try_num(...)` returns a number, or `nil` when
   the text is not a number — check for `nil` before doing math. (`num(...)`
   instead throws on bad input.)
6. Keywords (`when`, `else`, `unless`, `loop`, `repeat`, `until`, `from`,
   `to`, `through`, `in`, `by`, `new`, `for`, `match`, `record`, `enum`,
   `trait`, `impl`, `import`, `as`, `try`, `catch`, `throw`, `assert`,
   `defer`, `draw`, `stop`, `next`, `bail`, `skip`, `and`, `or`, `not`,
   `is`, `true`, `false`, `nil`) cannot be used as names at all — not for
   variables, not for parameters. Note `for` is reserved but is **not** a
   loop; it only appears in `impl Trait for Type`. Use `repeat x in xs`.
7. `0`, `""`, and `nil` are falsy; everything else is truthy. Values of
   different kinds are never equal: `1 == "1"` is `false`.

Errors are meant to be read: they show the line, the source, a caret, and
**What happened / How to fix** guidance.

## Syntax tour

Every block below is a complete program. Save it in the repository folder
and run `./vela <file>`; the expected output is in the comments.

### Functions, defaults, lambdas, pipe

```vela
add(a, b := 10) ==> a + b;        // b defaults to 10 when omitted
print(add(2, 3));                 // 5
print(add(2));                    // 12
print(3 |> add(4));               // 7 — pipe puts 3 in as the first argument
double := (x) ==> x * 2;          // lambda
print([1, 2, 3] |> map(double));  // [2, 4, 6]
```

Block-bodied functions return with `-> value;`. Functions also support
named arguments, optional runtime-checked type annotations
(`square(n: num) : num ==> n * n;`), closures, and multi-return tuples.

### Control flow

```vela
x := 5;
when x > 0 {
    print("positive");            // positive
} else {
    print("not positive");
}

repeat i from 0 through 2 {       // through is inclusive; `to` excludes the end
    print(i);                     // 0, then 1, then 2
}

repeat w in ["a", "b"] {
    print(w);                     // a, then b
}

n <- 0;
until n >= 3 { n <- n + 1; }
print(n);                         // 3
```

Also available: `else when`, `unless`, `loop` with `stop` / `next`,
`repeat i from A to B by S`, `repeat [k, v] in map`, and
`repeat N times { … }`.

### Data: arrays, maps, sets, ranges

```vela
xs := [10, 20, 30];
print(xs[0], xs[-1], xs[1:3]);        // 10 30 [20, 30]  (negative index counts from the end)
m := %{"name": "Vela", "age": 1};      // maps are written %{...}
print(m.name, m["missing"]);           // Vela nil  (a missing key reads as nil)
print(#{1, 2, 2, 3});                  // #{1, 2, 3}  (sets are written #{...})
[a, b] := [7, 8];                      // destructuring
print(a + b);                          // 15
print([...(0 to 10 by 2)]);            // [0, 2, 4, 6, 8]  (ranges are values)
print(type(1), type("s"), type([1]), type(nil), type(true));
                                       // num str arr nil bool
```

Strings are UTF-8 and counted by character for `len`, indexing, and
slicing. Maps print with sorted keys.

### Records, enums, and match

```vela
record Point { x: num, y: num }
p := new Point{x: 3, y: 4};            // fields are name- and type-checked
print(p.x, p.y);                       // 3 4

enum Shape { Point, Circle(r) }        // variants can carry data
area(s) ==> match s {
    Shape.Circle(r) => 3 * r * r,
    Shape.Point => 0,
    _ => -1,
};
print(area(Shape.Circle(5)));          // 75
print(area(Shape.Point));              // 0
```

`match` also supports guards (`n when n < 0 => …`), list and map patterns,
and a subjectless condition form. Records can have methods, and
`trait` / `impl Trait for Type` checks that a type provides the required
methods (see `examples/28_record_methods.vel` and
`examples/31_traits_impl.vel`).

### Errors and input

```vela
print(try_num("42"));                  // 42
print(try_num("nope"));                // nil — check before doing math
try {
    throw "boom";
} catch e {
    print("caught:", e);               // caught: boom
}
```

`defer` runs cleanup when a scope exits, and `assert(cond, "msg")` stops
the program with your message when the condition is false. For interactive
input use `ask("Your name? ")` or `readline()` (see
`examples/42_ask_say.vel`); `say(...)` is a readable alias of `print(...)`.

### Logic and small operators

```vela
print(1 and 2);                        // true (always a boolean)
print(false and (1 / 0));              // false — short-circuit, no error
print(nil ?? "fallback");              // fallback (nil-coalescing)
print("el" in "Vela");                 // true (membership)
```

Also: ternary `cond ? a : b`, optional chaining `m?.field`, `is` type and
emptiness tests (`x is num`, `xs is empty`), power `**`, and bitwise
`& | ^ << >> ~` on whole numbers.

### Modules and the standard library

```vela
import "std/math.vel" as M;            // whole module under a name
print(M.clamp(20, 0, 10));             // 10
import { upper } from "std/str.vel";   // or pick single functions
print(upper("vela"));                  // VELA
```

**Where imports look:** an import path is resolved relative to the file
doing the importing, then relative to the current working directory,
then in each `VELA_PATH` folder, then beside the `vela` program itself.
The standard library is not embedded in the binary, but because `std/`
sits beside it in the repository, `import "std/math.vel"` (or the short
`import "math"`) works from your own folder too. A bare
`import "path"` injects the module's names directly. Modules are
loaded once and cached; circular imports are an error.

### Drawing

```vela
draw 200 by 200 {
    paper(26, 26, 46);        // background color as r, g, b
    paint(233, 69, 96);       // fill color
    no_edge();                // no outline
    circle(100, 100, 80);     // center x, center y, diameter (not radius)
}
print(save_art("hello.bmp")); // writes hello.bmp in the current folder, prints: hello.bmp
```

`draw W by H { … }` is the block form; the same system is available as
functions (`canvas(w, h)`, `ground(...)`, `ink(...)` — `paper`/`paint` and
`ground`/`ink` are two names for the same operations). Shapes: `dot`,
`line`, `box`, `circle`, `ellipse`, `tri`, `poly`, plus `gradient`,
deterministic `noise(x, y)`, and per-pixel access. Colors are `r, g, b`
numbers, a single gray number, `rgb(...)` / `rgba(...)`, or `"#hex"`
strings. Origin is top-left, y grows downward. `save_art` writes BMP or
PPM chosen by extension — any other extension (for example `.png`)
silently writes and returns a `.bmp` file instead. Art files land in the
current working directory.


### AI: tensors and training neural nets

Vela has a native **tensor** type (like NumPy arrays / PyTorch
tensors) and an AI library in `std/ai.vel`: autograd, layers,
losses, optimizers, datasets — so you can build and train real
neural nets in Vela's own syntax. This trains XOR, the classic
problem a straight line cannot solve:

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

Tensors do broadcasting math and `@` matmul natively
(`tensor([[1, 2]]) @ tensor([[3], [4]])`), with shape errors that
show both shapes and how to fix the call. Tensors live on a
**device**: `"cpu"` always works; `"gpu"` runs through an OpenCL
backend when a GPU driver answers (`gpu_info()` reports honestly;
with no GPU it throws instead of pretending). GPU execution is
implemented but not yet verified on GPU hardware — see Honest
limits. Examples `81_tensors.vel` … `93_ai_training_tools.vel`
tour the whole stack, and TUTORIAL Part N teaches it step by step.

Train on **your own data** and keep the brain:

```vela
import "std/ai.vel" as AI;
set_seed(7);
data := AI.load_csv("examples/data/flowers.csv", "species");
split := AI.stratified_split(data.x, data.y, 0.8);
scaler := AI.fit_standardizer(split.x_train);
model := AI.mlp([4, 24, 3]);
params := AI.params_of(model);
opt := AI.adam(params, 0.01);
x_train := AI.apply_standardizer(split.x_train, scaler);
history := AI.train(250, () ==> AI.cross_entropy(
    model.forward(AI.constant(x_train)), split.y_train), opt, params, 0);
AI.save(model, "flowers.vela-model", opt, %{"epoch": 250});
loaded := AI.load("flowers.vela-model");   // exact weights, fresh program
print(AI.predict(AI.predict_model(loaded,
      AI.apply_standardizer(split.x_test, scaler))));
```

`std/ai.vel` (169 functions) also has CSV/JSON/JSONL/TXT/PGM-PPM
loaders with categorical encoding and missing-value handling,
char/word text datasets + generation, checkpoints with optimizer
resume, conv/pooling, embeddings, multi-head attention, a
transformer block and `AI.tiny_gpt`, RNN/GRU, dropout/batch-norm/
layer-norm with train/eval mode, detach/no-grad/freeze, gradient
clipping, LR schedulers, weight decay, early stopping, and
metrics (precision/recall/F1/AUC/MAE/R²). AI is not only chat:
example `89_ai_simulation.vel` puts a trained model inside a
physics simulation loop choosing actions.

## Running Vela

| Command | Meaning |
|---------|---------|
| `./vela` | Start the REPL |
| `./vela file.vel [args...]` | Run a program; `args()` returns the extra arguments as an array of strings |
| `./vela file.vel -- [args...]` | Same, but arguments may start with `-` (without `--`, `--help` / `--version` / `--tokens` anywhere are taken by Vela itself, not passed to your program) |
| `./vela --tokens file.vel` | Dump lexer tokens (`line<TAB>lexeme`) — a debugging aid |
| `./vela --version` (or `-V`) | Print version (`Vela 1.10.0`) |
| `./vela --help` (or `-h`) | Print help |

Exit code is `0` on success and `1` on any error (syntax error, runtime
error, missing file, unknown option), so Vela programs compose in shell
scripts.

### REPL

`./vela` with no file starts the REPL. Expressions echo their value and
may omit the trailing `;` (in files, `;` is required). Multi-line blocks
are accumulated until the braces balance, and bindings persist across
lines.

| Command | Meaning |
|---------|---------|
| `.help` | List REPL commands |
| `.vars` | List your bindings (prints nothing when there are none) |
| `.type <expr>` | Show the type of an expression, e.g. `.type [1, 2]` → `arr` |
| `.load <file>` | Run a `.vel` file in this session |
| `.clear` | Reset interpreter state (prints `state cleared`) |
| `exit` / `quit` | Leave the REPL |

### Troubleshooting

- **`make` fails / no compiler:** install a C++17 compiler and `make`
  first. On Windows, work inside WSL — native Windows builds do not work
  yet. The build is one large file compiled with `-O3`, so a silent minute
  is normal.
- **`cannot open module 'std/math.vel'`:** Vela looks beside your file,
  then in the current folder, then in each `VELA_PATH` folder, then
  beside the `vela` program itself — so `std/...` works from anywhere
  while `std/` sits next to the binary. The error lists every place
  searched; check the spelling against it (see
  [Modules](#modules-and-the-standard-library)).
- **`error: cannot open <file>`:** the path you passed does not exist from
  the current folder. Check the spelling and where you are (`pwd`).
- **Your program never ran and help/version printed instead:** an argument
  like `--help` was taken by Vela. Put `--` before your program's
  arguments: `./vela file.vel -- --help`.
- **Where did `hello.bmp` go?** Art output is written to the current
  working directory, which is the repository folder if you run examples
  from there.

## Feature map

| Area | What exists |
|------|-------------|
| Values | `nil`, numbers (doubles), strings with `${…}` interpolation, booleans, arrays, maps `%{}`, sets `#{}`, ranges, tuples, functions, record instances, enum variants |
| Bindings | `x := e` fixed, `x <- e` changeable, compound assignment (`+=`, …), destructuring `[x, y] := pair` and map destructuring |
| Control | `when` / `else when` / `else`, `unless`, `loop`, `repeat` (from/to/through/by, `in`, `times`), `until`, `stop` / `next` (+ `bail` / `skip`), `match` with patterns and guards |
| Functions | `name(params) ==> body`, block bodies with `->`, defaults, named arguments, typed parameters/returns (runtime-checked), lambdas, closures, pipe `\|>`, multi-return tuples |
| Structured data | `record` + `new`, record methods, `enum` with payloads, `trait` / `impl` |
| Errors | `try` / `catch` / `throw`, `defer`, `assert`, `try_num`, line + snippet + What happened / How to fix messages |
| Contracts & effects | `needs` / `promises answer`, record `always`, `check` blocks, `touches` declarations, `flow`/`give` lazy generators, `must` Result propagation, bytes, `borrow` FFI (explicit signatures) |
| Operators | arithmetic, `**`, comparison, `and` / `or` / `not`, `in`, `is`, ternary `? :`, `??`, `?.`, bitwise, string `+` |
| Modules | `import "path" as Name`, selective `import { f } from "path"`, bare `import "path"`, caching, circular-import detection |
| Builtins | console/input (`print`, `say`, `ask`, `readline`), conversion (`type`, `str`, `num`, `try_num`, `bool`), math + `PI`/`E`/`TAU`, strings, collections (`map`, `filter`, `reduce`, `sorted`, …), sets, files, JSON (`json_parse`, `json_stringify`), regex (`re_match`, `re_find_all`, `re_replace`), encoding (hex/base64), OS (`args`, `getenv`, `run`, `cwd`, `sleep`, `now`), art |
| Standard library | 86 modules in `std/`, written in Vela — 848 public functions (table below) |
| AI | Native tensors + `std/ai.vel` (169 functions): autograd, MLP/CNN (stride/padding/dilation)/embedding/attention/transformer/tiny-GPT/RNN/GRU/LSTM, own-data loaders (CSV/JSON/JSONL/TXT/images), checkpoints save/load/resume, int8 quantized export, schedulers/clipping/metrics |
| Art | `draw W by H { … }` / `canvas`, shapes, gradients, `noise`, `save_art` → BMP/PPM |

### Standard library — all 86 modules

Import with `import "std/<name>.vel" as X;` and call `X.function(...)`, or
import single functions selectively. 848 public functions in total;
each module file opens with a header that is the detailed contract
for its functions. The shared rule: **bad input throws a message
naming the function** — wrong types, negative/fractional counts, and
reversed bounds are never silently rounded, clamped, or swapped into
a plausible-looking answer. Deliberate `nil` answers (a conversion
with no numeric meaning, a lookup that found nothing) are documented
per function, with `_or`/fallback forms where `nil` could be a real
stored value. Most functions return new values; the mutating ones
(`bag.add`, `counter.inc`, `map.put`, `memo.set`, `queue.enqueue`,
`set.add`/`remove`, `stack.push_s`/`pop_s`) say so in their headers.

| Module | Purpose |
|--------|---------|
| `ai` | Build/train neural nets: autograd variables, `mlp`/`linear`/`sequential`, losses, `adam`/`sgd`, `blobs`/`moons`/`circles`, `split_data`, `batches`, `accuracy`, `confusion`, `gradcheck`, `train` |
| `art` | Drawing helpers: `pick_ink`, `blob`, `ring`, `ngon`, `star`, `checker`, `bar` (`checker` cell must be positive) |
| `bag` | Multiset counts; typed keys — `1` and `"1"` are different items |
| `cache` | Bounded LRU cache: `make(capacity)`, `get`/`put`/`get_or` (mutating), evicts least recently used |
| `cli` | Command-line parsing: `--out=x`, `-o x`, combined flags, `--`, help text |
| `check` | Test assertions: `assert_true`, `assert_false`, `assert_eq`, `assert_nil`, `assert_near`, `assert_throws`, `assert_contains`, `assert_not_eq` |
| `chunk` | Split lists into fixed-size pieces (`of`) / sliding windows (`slide`); bad size throws |
| `convert` | Safe conversions: `to_num`, `to_str`, `to_bool`, `to_int` (`to_bool` throws on unrecognized words) |
| `counter` | Counting maps, including `most_common` |
| `csv` | CSV parse/stringify with quoted fields; ragged rows throw naming the line |
| `date` | Calendar dates: ISO parse/format, add days/months, weekday, epoch conversion |
| `each` | Enumerable helpers: `keep`, `map_by`, `sum_by`, `tally_by`, `take_while`, `flat_map`, `scan` |
| `encode` | Hex and base64 both ways, HTML escape/unescape, JSON-as-text helpers, with validation |
| `env` | Environment, platform, argv, working directory |
| `find` | Search lists: `index_of`, `includes`, `find_first`, `find_first_or` |
| `fs` | Filesystem depth: stat, make_dir, rename/copy, walk, guarded remove_tree |
| `fmt` | Formatting: sign-aware `num_pad` (`-7` → `"-0007"`), `map_line`, `bracket`, `repeat_str` |
| `hash` | SHA-256, HMAC, PBKDF2 password hashing, secure tokens, UUIDs |
| `http` | HTTP client (`get`/`post`/`get_json`/`post_json`); http and cert-verified https |
| `io` | File read/write/append/exists/remove/list (`read` on a directory throws) |
| `iter` | `foreach`, `filter_map`, `fold`, `enumerate_list` |
| `json` | `parse` / `stringify` / `stringify_pretty` (indented, for files humans read) |
| `list` | List helpers: `head`/`head_or`, `last`/`last_or`, take/drop, uniq, flatten, chunks, … |
| `log` | Leveled logging with timestamps and sinks (stderr/file/function) |
| `logic` | Boolean helpers over lists: `all_true`, `any_true`, `none_true`, `if_then` |
| `map` | Map get/put/remove/merge/pick/omit/`invert` (invert throws on duplicate values), … |
| `math` | `clamp`, `lerp`, `in_range`, `even`, `odd`, `round_to`, … (reversed bounds throw) |
| `memo` | Tiny key/value memo maps, with `size` |
| `pair` | Two-element pairs |
| `path` | Path-string helpers: `join2`, `basename`, `dirname`, `extension` (repeated slashes collapse) |
| `queue` | FIFO queue (`enqueue` mutates; `take_front` returns `[value, new_queue]`) |
| `rand` | `unit`, `int_between` (inclusive; reversed/fractional bounds throw), `pick`, `chance`, `shuffle` |
| `range` | Inclusive integer range lists (`ints_by` step 0 throws) |
| `regex` | Linear-time regex that can never hang: matches/find/groups/split/replace/escape |
| `result` | Lightweight ok/err values: `unwrap`, `unwrap_or`, `map_ok`, `and_then`; forged shapes throw |
| `set` | Set helpers: `from_list`/`to_list`, add/remove, unite/common/without |
| `sort` | Stable ascending/descending sorts, plus `by_key`/`by_key_desc` for records and maps |
| `stack` | LIFO stack |
| `stats` | `mean`, `median`, `mode`, population `variance`, `stdev`, min, max, sum of squares |
| `str` | String helpers: upper/lower, pad, strip, replace, join, … |
| `stream` | Lazy sequences: count_from, cycle, map/filter/take/zip, fold |
| `table` | List-of-maps rows: column extraction, filtering |
| `tensor` | Tensor helpers: `describe`, `normalize`, `standardize`, `diag`/`trace`, `cosine`, `distance`, `one_hot`, `all_close` |
| `text` | Lines (CRLF-safe), words, title case, exact-width text padding/repeats |
| `test` | Test runner that continues past failures (`it`/`pending`/`group`/`run`) |
| `time` | `now_sec` (true seconds since the epoch), `sleep_ms`, `sleep_sec` |
| `url` | URL parse/build, percent-encoding, query maps |
| `util` | Identity, defaults, coalesce, repeat values |
| `rng` | Seeded reproducible RNG objects: next_int, choice, shuffle, state save/restore |
| `heap` | Binary-heap priority queue (min/max, stable ties) |
| `deque` | Double-ended queue, both ends O(1) amortized |
| `graph` | Weighted graphs: BFS/DFS, Dijkstra, toposort, components |
| `complex` | Complex numbers: arithmetic, polar, exp/log/sqrt |
| `fraction` | Exact rational arithmetic, always normalized |
| `ini` | INI config parse/stringify with typed getters |
| `semver` | Semantic versions: parse, compare, satisfies ^ ~ >= |
| `compress` | Pure-Vela LZ77+Huffman lossless text compression with checksum |
| `store` | Embedded key/value document store in one JSON file, atomic-ish writes |
| `task` | Cooperative tasks + bounded channels (no data races by construction) |
| `net` | TCP client/server, UDP, DNS lookup, websocket client (`ws://`/`wss://` verified) with explicit timeouts |
| `supervise` | Restart failing work with doubling backoff; watch task children `one_for_one`/`one_for_all` |
| `sqlite` | Real SQLite via system libsqlite3: open/exec/query/close with ? parameters |
| `web` | Build websites: pages, JSON answers, static files, templates; `site.serve(port)` |
| `gui` | Window apps: label/button/entry/checkbox/slider/canvas in Vela words (Tk underneath) |
| `term` | Terminal colour/bars/tables/questions; colour off when piped or NO_COLOR |
| `money` | Exact decimal amount + currency; mixing currencies throws |
| `duration` | Parse `1h30m`, arithmetic, format |
| `validate` | Email/phone/url/card shape checks returning `%{ok, reason}` |
| `geo` | Haversine distance, bearing, geohash/ungeohash |
| `template` | `{{name}}` render with optional HTML escaping; missing names throw |
| `diff` | Line diff, `show`, checked `apply` |
| `glob` | `*`/`?`/`**` matching and file `find` |
| `unicode` | Grapheme clusters, terminal width, Latin accent normalize |
| `archive` | ZIP create/list/read/extract + gzip, traversal-safe |
| `frame` | Dataframe: filter/sort/group/join/describe/CSV |
| `chart` | Bar/line/scatter/pie/histogram as SVG text |
| `yaml` / `toml` | Config subsets that round-trip; duplicates throw |
| `parallel` | Isolated worker processes, deterministic ordered results |
| `wav` | WAV audio: read/write PCM (8/16/24/32-bit + float), synthesize tones, mix/normalize/slice |
| `image` | Raster images: PPM/PGM/BMP read/write, grayscale/flip/rotate/crop/resize/blur/histogram |
| `cron` | Cron schedules: parse/match/next run/describe, names, steps, @daily nicknames (UTC) |
| `i18n` | Locales: CLDR plurals, number/percent formats, ordinals, message catalogs with fallback |
| `markdown` | Markdown subset to safe HTML/plain text, headings, links, slugs |
| `docs` | Documentation site generator: module headers + SPEC to static HTML (`projects/docs-site`) |
| `coverage` | Line coverage over the debugger: covered/uncovered lines (`projects/coverage`) |

## Examples

`examples/` holds 129 `.vel` files: 128 numbered programs plus
`utils_mod.vel`, a helper module used by the module examples. Numbering
runs 01–65 for language and standard library (there are no 66–69),
70–80 for visual art, 81–93 for tensors/AI, 94–102 for the
grand-sweep tools and exact numbers, 103–106 for comprehensions,
record defaults, literals, and the everyday std modules, 107 for
set snapshots and honest division, 108–110 for exhaustive match/
traits, contracts/check blocks, and destructuring defaults/format/peek,
111 flows, 113 `must`/richer types, 114 bytes/`borrow` FFI, 115 net,
116 `touches` effects, 117 supervise, 118 archive/gzip, 119 frame/chart,
120 yaml/toml, 121 parallel, 122 static contract warnings,
123 wav audio, 124 image files, 125 cron schedules, 126 i18n, 128 ffi deeper, 129 markdown
messages, 127 borrow callbacks/shapes, 130 registry server,
131 docs site, 132 coverage, and 133 harbour ledger (there is no 112). Highlights:

- `01_hello.vel` — first program · `02_bindings.vel` — `:=` vs `<-`
- `03_functions.vel` / `04_lambdas_pipe.vel` — functions, defaults, pipe
- `11_records.vel`, `12_enums_match.vel`, `31_traits_impl.vel` — structured data
- `21_modules.vel`, `35_selective_import.vel` — imports
- `42_ask_say.vel`, `43_readable_syntax.vel` — input and readable aliases
- `70_art_hello.vel` … `80_art_clean_style.vel` — drawing (these write
  `.bmp` files into the current folder)
- `81_tensors.vel` — tensors, matmul, broadcasting, devices
- `82_ai_xor.vel` · `83_ai_moons.vel` · `84_ai_regression.vel` ·
  `85_ai_digits.vel` — train real neural nets (XOR, moons, regression,
  noisy digit pictures)

All 128 numbered examples currently pass. The broad self-check is:

```bash
./vela examples/45_full_language_audit.vel   # prints FULL_AUDIT_OK
```

### Tests

The regression suites live in `audit-tests/`; run them from the repo
root so `std/...` imports resolve:

```bash
./vela audit-tests/audit_suite.vel            # regression checks in numbered sections
./vela audit-tests/std_all.vel                # behaviour checks, all 86 std modules
./vela audit-tests/scenarios_core.vel         # 7 real programs, 46 checks
./vela audit-tests/scenarios_text.vel         # 131 checks
./vela audit-tests/scenarios_collections.vel  # 194 checks
./vela audit-tests/scenarios_math.vel         # 113 checks
./vela audit-tests/scenarios_system.vel       # 82 checks
./vela audit-tests/scenarios_ai.vel           # 136 checks: tensors, autograd, training, checkpoints, layers
./vela audit-tests/scenarios_grand.vel        # 77 checks: tail calls, safe regex, csv/date/hash/cli/stream/fs, conv/LSTM/quantize
./vela audit-tests/scenarios_keep.vel         # 28 checks: tail positions, markers, forged shapes, tasks, sqlite, profiler
./vela audit-tests/scenarios_round3.vel       # bigint, cycle collector, variadics/spread, sqlite, web helpers, term, local download
./vela audit-tests/scenarios_round4.vel       # exact decimals and the timer loop (after/every/cancel_timer/run_loop)
./vela audit-tests/scenarios_bytes_ffi.vel    # bytes and borrow FFI
./vela audit-tests/scenarios_net.vel          # TCP/UDP/websocket on loopback
./vela audit-tests/vm_suite.vel               # bytecode VM behaviour (see also vm_test.sh differential)
```

`audit_suite.vel` pins individual promises that once broke (crashes,
silent wrong answers). `std_all.vel` exercises every std module the
way a real program would. The `scenarios_*.vel` suites are whole
small programs — a shop, a receipt formatter, a grade report, a file
job — with exact expected outputs asserted throughout, not toy
one-call asserts: they prove features work combined. A failure throws
`FAILED: <name>` and stops at the first broken promise; success
prints the check count. (`scenarios_system.vel` expects the repo root
as working directory and no extra command-line arguments.)

`make test` runs the audit suite, `std_all`, every scenario suite,
the formatter/build/package tool tests
(`audit-tests/tools_test.sh`), and a `vela fmt --check` over
`std/`, `examples/`, and `projects/`. Honest limits of the gate:
live HTTPS against the public internet, GUI windows on a real
desktop, the debugger's interactive session, and macOS/Windows
builds are **not** exercised by these suites — they are verified
manually and say so where they are described.

## Documentation map

| Document | Read it for |
|----------|-------------|
| **README.md** (this file) | What Vela is, building it, the syntax tour, and where everything lives |
| [TUTORIAL.md](TUTORIAL.md) | Learning the language step by step — start here after the quickstart; Parts A–D cover foundations, control, functions, and collections, later parts cover modules, errors, records/enums, art, builtins, std, and the REPL |
| [explain.md](explain.md) | A narrative explanation of how the language behaves and why |
| [SPEC.md](SPEC.md) | The behavior reference (working draft): intended semantics; where SPEC and implementation disagree, one of them has a bug |
| [ROADMAP.md](ROADMAP.md) | Honest status: what works today, what is decided against, and what comes next |
| `examples/` | Runnable programs for nearly every feature |
| `std/` | The standard library source — small, readable Vela modules |

New here? Quickstart above → TUTORIAL Parts A–D → run the examples that
match what you just read.

## Real apps: web, windows, terminal, standalone programs

**Websites** (`std/web.vel`) — Vela is the backend, the browser shows
HTML/CSS/JS, and the page's JavaScript `fetch()`es Vela's JSON answers:

```vela
import "std/web.vel" as Web;
site := Web.site();
site.page("/", (req) ==> "<h1>Hello from Vela</h1>");
site.page("/hello/:name", (req) ==>
    "<h1>Hello " + Web.escape(req.params.name) + "</h1>");
site.answer("GET", "/api/time", (req) ==> Web.json(%{now: now()}));  // now() is milliseconds since the epoch
site.files("/static", "public");
site.serve(8080);
```

Run the full demo and open <http://127.0.0.1:8080/>:

```bash
./vela projects/web-demo/main.vel
```

**Window apps** (`std/gui.vel`) — buttons, entries, checkboxes,
sliders and a drawing canvas, in Vela words (needs a desktop display
and the Tk libraries; verified on Linux/Xvfb):

```vela
import "std/gui.vel" as Gui;
win := Gui.window("Counter", 420, 320);
count <- 0;
shown := win.label("shown", "0");
win.button("plus", "Add one", () ==> {
    count <- count + 1;
    shown.show(str(count));
});
win.wait();
```

```bash
./vela projects/counter-app/main.vel
```

**Standalone apps** — bundle the interpreter, your program and every
import into one executable with your name (and icon on Linux):

```bash
./vela build projects/counter-app/main.vel --name Counter --icon Vela.png
./Counter            # runs anywhere, no Vela install needed
```

On Windows use WSL for now: a native mingw build does not compile
yet (POSIX APIs need shims — ROADMAP item 11), so `MyApp.exe` is not
available until that port lands. A Linux build named `.exe` is
still a Linux program — `vela build` says so instead of pretending.

**Terminal apps** (`std/term.vel` + `std/cli.vel`) — colour, progress
bars, tables, questions, key presses:

```bash
./vela build projects/notes-cli/main.vel --name notes
./notes add "buy milk" && ./notes list
```

**Downloading files and fetching packages:**

```vela
import "std/http.vel" as Http;
Http.download("https://example.com/big.zip", "big.zip",
    %{sha256: "expected fingerprint",
      progress: (got, total) ==> print(got, "/", total)});
```

```bash
./vela pkg add https://github.com/someone/their-vela-lib.git
./vela pkg list        # what was fetched (vela.lock records it)
./vela pkg update      # pull newer code
./vela pkg remove their-vela-lib
```

There is no central Vela registry yet — you give the address, like
`pip install git+https://...`. Fetched code lands in `packages/`.
A **local registry index** also works: point `VELA_REGISTRY` at a
folder holding `index.txt` (lines: `name version source
[dep@constraint,...]`), then `vela pkg search` and
`vela pkg add alpha@^1.0.0` solve versions (`^`, `~`, `>=`, exact)
and fetch the whole dependency closure. That is the design a hosted
registry would serve; none is faked.

**Exact decimal money** — a number ending in `d` never floats:
`0.1d + 0.2d == 0.3d`, `decimal("19.99")`, scale preserved
(`1.20d` prints `1.20`), `decimal_round(price, 2)` rounds half-even.
Division rounds half-even to 12 places past the operand scale.

**Debugger + event loop** — `vela debug app.vel --break 5` pauses
there (`step`, `next`, `locals`, `print name`, `stack`, `continue`,
`quit`). `after(ms, fn)`, `every(ms, fn)`, `cancel_timer(id)` and
`run_loop()` give timer-driven async without threads.

**Exact big integers** — a number ending in `n` never rounds:
`2n ** 200`, `fact(50n)`, JSON ids stay exact. `...rest` collects
extra arguments and `f(...xs)` spreads a list into a call. Cycles
are garbage-collected (`gc_collect()`, `gc_stats()`), `https://`
verifies real certificates, and editors can use `vela lsp`
(diagnostics, completion, symbols, formatting, hover).

## Honest limits

- **GPU training is implemented but unverified.** Tensors accept a
  `"gpu"` device backed by OpenCL kernels loaded at runtime, and
  `gpu_info()` reports what answered. The development machine has no
  GPU, so GPU kernel execution has not been verified on hardware yet;
  asking for `"gpu"` with no GPU driver is a clean error, never a
  silent CPU pretend. CPU training is fully verified.
- **Interpreted, by design.** Programs run on an in-memory stack
  bytecode VM by default, with transparent per-function fallback to
  the tree-walker for exotic constructs (`--no-vm` or `VELA_VM=0`
  selects tree-walking only; SPEC §12.3). `vela build` bundles the
  interpreter with your program (one file, runs anywhere on the same
  system); it does not compile Vela to machine code, and there is no
  persistent bytecode file format.
- **Cooperative tasks, not parallel threads.** One task runs at a
  time (channels hand control over), so there are no data races — and
  no multi-core speedup yet.
- **No central package registry** yet; FFI is `borrow` (§9.1 of SPEC) with explicit signatures. `vela pkg` fetches
  from addresses or a local registry index; the debugger covers the
  main file (module internals are not stepped into yet).
- **Numbers:** plain numbers are doubles; an integer literal past
  2^53 (`9007199254740993`) is an exact bigint by itself, `123n`
  forces bigint at any size, and `19.99d` is for
  exact decimal money.
- **Window apps** need the Tk libraries and a display (verified on
  Linux/X11 + Xvfb; Windows/macOS unverified). **HTTPS** needs OpenSSL
  on the system and says so plainly when it is missing.
- **Recursion is capped** at call depth 2000, with a clean error rather
  than a crash — but **tail calls reuse the frame**, so tail recursion
  (`-> f(...)` as a function's last act) runs in constant stack.
- **POSIX build only** (Linux/macOS/WSL); no native Windows build yet.
- **Imports** resolve beside the importing file, then the current
  folder, then `VELA_PATH`, then beside the `vela` binary (how `std/`
  is found from anywhere) — see the module rule above.
- **Programs are trusted code.** Builtins can read/write files and
  `run(...)` executes shell commands, so treat `.vel` files like shell
  scripts: only run ones you trust.

## Project layout

| Path | Role |
|------|------|
| `vela.cpp` + `src/` | The interpreter: `vela.cpp` (entry/CLI) plus section modules in `src/` (lexer, values, AST, interp, tensor, eval, exec, FFI, VM, art, regex, archive, parallel, builtins, parser, modules, CLI, formatter, build, namecheck, LSP, contracts, main), built as separate translation units sharing `src/vela.hpp` |
| `Makefile` | `make` builds `./vela`; `make test` runs the regression gate; `make clean` removes it |
| `README.md` | This front door |
| `TUTORIAL.md` | Step-by-step language tutorial |
| `explain.md` | Narrative explanation of behavior |
| `SPEC.md` | Behavior specification (working draft) |
| `ROADMAP.md` | Status and direction |
| `examples/` | 128 numbered example programs (01–65 language/std, 70–80 art, 81–93 AI, 94–133 tools/apps/exact numbers/everyday std/contracts/flows/must/archive/frame/chart/yaml/toml/parallel/wav/image/cron/i18n/borrow-callbacks/registry/docs/coverage/harbour-ledger, plus a helper module) |
| `projects/` | Runnable apps: web-demo (website), sail-focus + counter-app (window), notes-cli (terminal), story-ai (tiny GPT), registry-server (reference package registry in Vela), docs-site + coverage (tool shells) |
| `std/` | 86 standard-library modules written in Vela (848 public functions) |
| `audit-tests/` | Regression suites: audit checks, std behaviour checks, and scenario programs (see Tests above) |
| `Vela.png` | Project logo |
| `LICENSE` | Apache License 2.0 |

## License

Licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE) or
<http://www.apache.org/licenses/LICENSE-2.0>.
