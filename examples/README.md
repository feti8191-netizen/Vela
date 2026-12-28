# Vela examples

129 `.vel` files: 128 numbered examples (`01`–`65`, `70`–`133`; there are
no `66`–`69` and no `112`) plus `utils_mod.vel`, the helper module imported by
`21_modules.vel`.

## Running them

Build the interpreter, then run examples **from the repo root** — the
`std/...` imports in many examples resolve relative to the working
directory:

```sh
make
./vela examples/01_hello.vel
```

Notes:

- `19_json_files.vel` and `48_std_io_range.vel` write small files under
  `/tmp`. `26_os.vel` runs `uname -s`.
- The art examples (`70`–`80`) write `.bmp` images into the current
  directory.
- `38`–`41` keep their historical `codegen` filenames, but there is no
  build/compile step in Vela — they are ordinary interpreter examples.
- `utils_mod.vel` is a module, not a demo: running it directly prints
  nothing.

## Language basics (01–14)

| File | Shows |
|------|-------|
| [01_hello.vel](01_hello.vel) | `print` and comments |
| [02_bindings.vel](02_bindings.vel) | `:=` fixed vs `<-` changeable bindings |
| [03_functions.vel](03_functions.vel) | Named functions, `->` return, defaults, named args |
| [04_lambdas_pipe.vel](04_lambdas_pipe.vel) | Lambdas and the `\|>` pipe |
| [05_control.vel](05_control.vel) | `when`/`else`, `loop`, `bail`, `skip` |
| [06_until_unless.vel](06_until_unless.vel) | `until` and `unless` |
| [07_ranges.vel](07_ranges.vel) | Ranges: `to`, `through`, `by` |
| [08_arrays_slices.vel](08_arrays_slices.vel) | Arrays, indexing, slices, spread, slice assignment |
| [09_destructure.vel](09_destructure.vel) | Array and map destructuring |
| [10_maps.vel](10_maps.vel) | Map literals `%{}`, field access, `?.` |
| [11_records.vel](11_records.vel) | Records: declare, `new`, fields, `is` |
| [12_enums_match.vel](12_enums_match.vel) | Enums and `match` |
| [13_errors_defer.vel](13_errors_defer.vel) | `throw` / `try` / `catch` / `defer` |
| [14_closures.vel](14_closures.vel) | Closures and higher-order functions |

## Library and data (15–30)

| File | Shows |
|------|-------|
| [15_math.vel](15_math.vel) | Math built-ins and constants (`PI`, `E`, …) |
| [16_collections.vel](16_collections.vel) | `sorted`, `map`, `filter`, and friends |
| [17_strings.vel](17_strings.vel) | Strings, `${...}` interpolation, regex |
| [18_sets.vel](18_sets.vel) | Sets `#{} ` and set algebra |
| [19_json_files.vel](19_json_files.vel) | `json_stringify`/`json_parse`, file I/O |
| [20_bitwise_types.vel](20_bitwise_types.vel) | Bitwise ops, `is`, `assert`, tuples, `??` |
| [21_modules.vel](21_modules.vel) | `import ... as` with [utils_mod.vel](utils_mod.vel) |
| [22_operators.vel](22_operators.vel) | Arithmetic, comparison, logic, ternary |
| [23_cond_match.vel](23_cond_match.vel) | Subjectless (cond-style) `match` |
| [24_encoding_dir.vel](24_encoding_dir.vel) | `base64_encode`, `hex_encode`, `list_dir` |
| [25_try_num.vel](25_try_num.vel) | Soft number conversion with `try_num` |
| [26_os.vel](26_os.vel) | `platform`, `cwd`, `run`, environment |
| [27_enum_data.vel](27_enum_data.vel) | Enum payloads + `match` unpacking |
| [28_record_methods.vel](28_record_methods.vel) | Record methods with implicit `self` |
| [29_tuples.vel](29_tuples.vel) | Tuple literals `(a, b, ...)` |
| [30_strings_extra.vel](30_strings_extra.vel) | More string built-ins |

## Records, traits, readable syntax (31–45)

| File | Shows |
|------|-------|
| [31_traits_impl.vel](31_traits_impl.vel) | `trait`, `impl Trait for Type`, inherent `impl` |
| [32_map_repeat.vel](32_map_repeat.vel) | `repeat [k, v] in map` |
| [33_multi_return.vel](33_multi_return.vel) | Returning several values and destructuring them |
| [34_std_modules.vel](34_std_modules.vel) | Importing `std/str` and `std/list` |
| [35_selective_import.vel](35_selective_import.vel) | `import { name } from "..."` |
| [36_set_ops.vel](36_set_ops.vel) | `union`, `intersect`, `difference` |
| [37_match_default.vel](37_match_default.vel) | Uncovered `match` fails with a clear error |
| [38_codegen_core.vel](38_codegen_core.vel) | Core basics: bindings, `repeat`, `when` |
| [39_codegen_funcs.vel](39_codegen_funcs.vel) | Functions and pipes |
| [40_codegen_more.vel](40_codegen_more.vel) | Compound assignment, ternary, `assert` |
| [41_codegen_logic.vel](41_codegen_logic.vel) | `??`, `&&`, `\|\|`, ranges, `is` |
| [42_ask_say.vel](42_ask_say.vel) | `say` (and `ask`, the `readline` alias) |
| [43_readable_syntax.vel](43_readable_syntax.vel) | `and`/`or`, `is empty`, `stop`/`next` |
| [44_in_not_times.vel](44_in_not_times.vel) | `in`, `not`, `repeat N times` |
| [45_full_language_audit.vel](45_full_language_audit.vel) | Long tour of the whole language |

## Standard library (46–65)

Each imports modules from `std/` (run from the repo root):

| File | Modules |
|------|---------|
| [46_std_expanded.vel](46_std_expanded.vel) | `std/str`, `std/list`, `std/math` |
| [47_std_map_set_json.vel](47_std_map_set_json.vel) | `std/map`, `std/set`, `std/json` |
| [48_std_io_range.vel](48_std_io_range.vel) | `std/range`, `std/io`, `std/list` |
| [49_std_text_time.vel](49_std_text_time.vel) | `std/text`, `std/time`, `std/str` |
| [50_std_check.vel](50_std_check.vel) | `std/check`, `std/math`, `std/list` |
| [51_std_path.vel](51_std_path.vel) | `std/path`, `std/check` |
| [52_std_rand_smoke.vel](52_std_rand_smoke.vel) | `std/rand`, `std/check`, `std/list` |
| [53_std_env.vel](53_std_env.vel) | `std/env`, `std/check` |
| [54_std_logic_encode.vel](54_std_logic_encode.vel) | `std/logic`, `std/encode`, `std/check` |
| [55_std_stats.vel](55_std_stats.vel) | `std/stats`, `std/check` |
| [56_std_table.vel](56_std_table.vel) | `std/table`, `std/check`, `std/stats` |
| [57_std_stack.vel](57_std_stack.vel) | `std/stack`, `std/check` |
| [58_std_queue.vel](58_std_queue.vel) | `std/queue`, `std/check` |
| [59_std_pair_result.vel](59_std_pair_result.vel) | `std/pair`, `std/result`, `std/check` |
| [60_std_counter.vel](60_std_counter.vel) | `std/counter`, `std/check` |
| [61_std_sort_memo.vel](61_std_sort_memo.vel) | `std/sort`, `std/memo`, `std/check` |
| [62_std_chunk_find.vel](62_std_chunk_find.vel) | `std/chunk`, `std/find`, `std/check` |
| [63_std_convert.vel](63_std_convert.vel) | `std/convert`, `std/check` |
| [64_std_iter.vel](64_std_iter.vel) | `std/iter`, `std/check` |
| [65_std_fmt_bag.vel](65_std_fmt_bag.vel) | `std/fmt`, `std/bag`, `std/check` |

## Drawing (70–80)

These write `.bmp` files into the current directory.

| File | Shows |
|------|-------|
| [70_art_hello.vel](70_art_hello.vel) | First canvas: `canvas`, `ground`, `ink` |
| [71_art_grid.vel](71_art_grid.vel) | Grid of shapes with nested `repeat` |
| [72_art_spiral.vel](72_art_spiral.vel) | Spiral drawing |
| [73_art_noise.vel](73_art_noise.vel) | Per-pixel noise |
| [74_art_particles.vel](74_art_particles.vel) | Particles with `std/art` helpers |
| [75_art_shapes.vel](75_art_shapes.vel) | Shape helpers from `std/art` |
| [76_art_bars.vel](76_art_bars.vel) | Bar chart from data |
| [77_art_gradient_h.vel](77_art_gradient_h.vel) | Horizontal gradient |
| [78_art_checker_bars.vel](78_art_checker_bars.vel) | Checkerboard and bars |
| [79_art_draw_block.vel](79_art_draw_block.vel) | The `draw W by H { ... }` block |
| [80_art_clean_style.vel](80_art_clean_style.vel) | Clean `draw`-block style |

## Tensors and AI (81–93)

| File | Shows |
|------|-------|
| [81_tensors.vel](81_tensors.vel) | Native tensors: matmul, broadcasting, reductions, devices, `gpu_info()` |
| [82_ai_xor.vel](82_ai_xor.vel) | Train an MLP on XOR; gradcheck + loss falling to perfect predictions |
| [83_ai_moons.vel](83_ai_moons.vel) | Moons classification, mini-batches, held-out test accuracy + confusion |
| [84_ai_regression.vel](84_ai_regression.vel) | Learn `y = 3x - 2` from noisy data |
| [85_ai_digits.vel](85_ai_digits.vel) | Read noisy 5×5 digit pictures with an MLP |
| [86_ai_csv_train.vel](86_ai_csv_train.vel) | Train on your own CSV (`data/flowers.csv`), save the brain |
| [87_ai_load_predict.vel](87_ai_load_predict.vel) | Load the saved brain in a fresh program and predict (run 86 first) |
| [88_ai_text.vel](88_ai_text.vel) | Train on a .txt file, generate text |
| [89_ai_simulation.vel](89_ai_simulation.vel) | AI inside a physics simulation, choosing actions |
| [90_ai_data_formats.vel](90_ai_data_formats.vel) | JSONL records, PGM image, bag-of-words |
| [91_ai_conv.vel](91_ai_conv.vel) | CNN: conv + pool + batch-norm + dropout learns shapes |
| [92_ai_tiny_gpt.vel](92_ai_tiny_gpt.vel) | Tiny GPT (attention/transformer) learns and generates text |
| [93_ai_training_tools.vel](93_ai_training_tools.vel) | Stratified split, loader, scheduler, clipping, metrics, freeze, transform |

## Tools and exact numbers (94–129)

| File | Shows |
|------|-------|
| [94_tail_regex.vel](94_tail_regex.vel) | Tail-call recursion to 1,000,000 + safe regex with capture groups |
| [95_data_tools.vel](95_data_tools.vel) | CSV, dates, SHA-256/password hashing, URL, logging |
| [96_streams_cli.vel](96_streams_cli.vel) | Lazy streams, CLI parsing, test runner |
| [97_tasks_sqlite.vel](97_tasks_sqlite.vel) | Cooperative tasks + channels, real SQLite database |
| [98_big_numbers.vel](98_big_numbers.vel) | Exact big integers (`2n ** 200`), `...rest`/spread, top-level defer, cycle collector |
| [99_web_and_terminal.vel](99_web_and_terminal.vel) | Web templates/escaping/page reading, terminal colour/bars/tables (full apps in `projects/`) |
| [100_decimal_debug_loop.vel](100_decimal_debug_loop.vel) | Exact decimal money, event-loop timers, debugger entry point |
| [101_exact_numbers.vel](101_exact_numbers.vel) | Exact bigint/decimal everywhere a number works: math, indexes, ranges, repeat, match |
| [102_honest_answers.vel](102_honest_answers.vel) | Honest answers: named-arg methods/pipes, typed group_by keys, range step printing, strings inside interpolation |
| [103_comprehensions.vel](103_comprehensions.vel) | Comprehensions in Vela words: list, map, and set forms with guards |
| [104_record_defaults.vel](104_record_defaults.vel) | Record field defaults, spread copy with overrides, shorthand fields |
| [105_literals_and_imports.vel](105_literals_and_imports.vel) | Raw strings, hex/binary literals, short std imports |
| [106_everyday_std.vel](106_everyday_std.vel) | Everyday std: money, duration, validate, geo, template, diff, glob, unicode |
| [107_set_snapshots.vel](107_set_snapshots.vel) | Sets hold snapshots of members; mixed plain/bigint division never truncates silently |
| [108_match_traits_plus.vel](108_match_traits_plus.vel) | Exhaustive enum/bool match, or/range patterns, trait default methods, same-record Plus |
| [109_contracts_checks.vel](109_contracts_checks.vel) | Contracts (`needs`/`promises`/`answer`), record `always` invariants, `defer when done/failed`, `check` blocks |
| [110_defaults_spread_format_peek.vel](110_defaults_spread_format_peek.vel) | Destructuring defaults (absent fires, present nil stays), map spread with later-wins, interpolation format specs exact for decimal/bigint, `peek` debug prints |
| [111_flows.vel](111_flows.vel) | Flows: lazy generators (`flow`/`give`), `next()`, pipelines, defer cleanup, single-use errors |
| [113_must_and_richer_types.vel](113_must_and_richer_types.vel) | `must` Result propagation (unwrap ok, return err at once) and richer annotations: `arr<num>`, `map<str, num>`, `str?`, `num \| str` |
| [114_bytes_and_borrow.vel](114_bytes_and_borrow.vel) | Bytes: `bytes"hi"`, index/slice/concat, text/hex/base64 conversion, file bytes; `borrow` FFI to libm/libc with explicit signatures |
| [115_net_tcp_udp_websocket.vel](115_net_tcp_udp_websocket.vel) | Networking: DNS lookup, TCP client/server lines + raw chunks, UDP packets, websocket client shape (`ws://`/`wss://`) |
| [116_touches_effects.vel](116_touches_effects.vel) | Effects: `touches files, net` / `touches nothing` declarations checked transitively and at runtime |
| [117_supervise_restarts.vel](117_supervise_restarts.vel) | Supervision: restart failing work with backoff, `one_for_one` task children |
| [118_archive_gzip.vel](118_archive_gzip.vel) | ZIP create/list/read + gzip, traversal-safe extraction |
| [119_frame_chart.vel](119_frame_chart.vel) | Dataframe filter/group/describe + SVG bar chart |
| [120_yaml_toml.vel](120_yaml_toml.vel) | YAML/TOML subsets that round-trip |
| [121_parallel_together.vel](121_parallel_together.vel) | Isolated worker processes, deterministic ordered results |
| [122_contracts_static.vel](122_contracts_static.vel) | Static contract warnings in `vela check` + runtime guards |
| [123_wav_audio.vel](123_wav_audio.vel) | WAV audio read/write, tones, mixing |
| [124_image_files.vel](124_image_files.vel) | Raster images: PPM/PGM/BMP, transforms, histogram |
| [125_cron_schedules.vel](125_cron_schedules.vel) | Cron schedules: parse, match, next run |
| [126_i18n_messages.vel](126_i18n_messages.vel) | Locales, plurals, message catalogs |
| [127_borrow_callbacks_shapes.vel](127_borrow_callbacks_shapes.vel) | FFI callbacks and C shapes by value (`borrow`) |
| [128_ffi_deeper.vel](128_ffi_deeper.vel) | Variadic borrow tails, nested/array C shapes |
| [129_markdown_notes.vel](129_markdown_notes.vel) | Markdown notes to safe HTML with std/markdown |
| [130_registry_server.vel](130_registry_server.vel) | Reference package registry core: publish/fetch/audit with SHA-256 |
| [131_docs_site.vel](131_docs_site.vel) | Generate the docs site from std headers + SPEC with std/docs |
| [132_coverage.vel](132_coverage.vel) | Line coverage with std/coverage: the lines that never ran |
| [133_harbour_ledger.vel](133_harbour_ledger.vel) | One whole program: exact-money ledger, enum orders, flow deliveries, harbour graph route, glob filing, CSV round-trip |
