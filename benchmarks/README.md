# Vela benchmarks

Small, fixed programs that measure the interpreter on real shapes of
work. Every program prints a checkable result (stated in its header
comment), uses no randomness, and runs the same data every time, so
numbers are comparable across changes and machines.

## Run

From this folder, with `vela` built at the repository root:

```sh
./run.py            # uses ../vela
./run.py /path/to/vela
```

Each benchmark runs 3 times; the best (least noisy) time is reported.

## The programs

| File | Measures |
|------|----------|
| `bench_fib.vel` | Recursive `fib(25)` — function calls + arithmetic |
| `bench_loop.vel` | Plain loop summing 1..2,000,000 |
| `bench_maps.vel` | 100,000 map increments over 500 keys |
| `bench_sort.vel` | `sorted()` on 20,000 fixed scrambled numbers |
| `bench_strings.vel` | 50,000 `text +=` appends, then `join` of 20,000 parts |
| `bench_matmul.vel` | Native tensor matmul 256×256 @ 256×256, 20 times |
| `bench_train.vel` | Train MLP [2, 32, 2] on 512 blob rows, 100 full-batch Adam epochs (autograd) |
| `bench_tail.vel` | 100,000 tail calls in constant stack — trampoline cost per hop |
| `bench_flow.vel` | 200,000 lazy flow pulls (`give`/`repeat`) — hand-off cost per value |
| `bench_exotic.vel` | 100,000 `is` + slice tree-walk subtrees in a 60-local VM function |

## Measured

2026-12-22, Linux x86-64 (shared CI-class VM, so treat absolute times
as rough; ratios between runs on the same machine are the signal):

```
bench_fib.vel         1.96 s   fib(25) = 75025
bench_loop.vel        0.75 s   sum 2000001000000
bench_maps.vel        0.26 s   keys 500 total 100000 word7 200
bench_sort.vel        0.04 s   first 0 last 19999 sum 199990000
bench_strings.vel     0.17 s   len 250000 joined len 99999
```

`bench_strings.vel` was 1.88 s before 2026-12-22: `text += piece` in a
loop copied the whole string on every append (quadratic). It now
appends in place, which is safe because strings are values in Vela —
another name holding the old text has its own copy.

Rule (ROADMAP item 8): no performance claim in the docs without a
benchmark here that reproduces it. When you change the interpreter,
run these before and after and update the table with the date and
machine.

AI benchmarks measured 2026-12-23, same VM class:

```
bench_matmul.vel      0.099 s   matmul 256x256 x20 mean 256
bench_train.vel       0.469 s   train mlp 100 epochs accuracy 0.99609375
```

335 million multiply-adds of matmul in ~0.1 s is the native tensor
core doing the work (the same loops written in Vela would be orders
of magnitude slower); 100 epochs of forward+backward+Adam on 512
rows in under half a second is the autograd graph on top of it.

Keep-working round measured 2026-12-23, same VM class (shared, noisy;
no regression beyond noise vs the tables above):

```
bench_fib.vel         2.387 s   fib(25) = 75025
bench_loop.vel        0.813 s   sum 2000001000000
bench_maps.vel        0.289 s   keys 500 total 100000 word7 200
bench_matmul.vel      0.101 s   matmul 256x256 x20 mean 256
bench_sort.vel        0.046 s   first 0 last 19999 sum 199990000
bench_strings.vel     0.173 s   len 250000 joined len 99999
bench_train.vel       0.536 s   train mlp 100 epochs accuracy 0.99609375
```

Bytecode VM measured 2026-12-25, Linux x86-64 shared VM (noisy, so
ratios on this machine are the signal, not absolute times). Each
configuration ran 7 times interleaved; best time shown. "Before" is
the pre-VM `-O3` binary from the same working tree; "tree" is the
new binary with `VELA_VM=0`. Outputs were identical in all three.

| Benchmark | Before | VM | Tree (`VELA_VM=0`) | VM vs before |
|---|---:|---:|---:|---:|
| `bench_fib.vel` | 0.203 s | 0.138 s | 0.206 s | 1.47x |
| `bench_loop.vel` | 0.609 s | 0.501 s | 0.610 s | 1.22x |
| `bench_maps.vel` | 0.315 s | 0.268 s | 0.330 s | 1.18x |
| `bench_strings.vel` | 0.171 s | 0.159 s | 0.171 s | 1.07x |
| `bench_tail.vel` | 0.104 s | 0.082 s | 0.111 s | 1.26x |
| `bench_sort.vel` | 0.049 s | 0.046 s | 0.054 s | 1.07x |

This is a modest first-VM speedup, not an order of magnitude: the
tree-walker already had slot caching and in-place string append, and
native helpers (sorting, map/string internals) dominate some of
these programs. No benchmark regressed in this run.

v1.7.0 finisher measured 2026-12-26, same VM class (best of 3):

```
bench_fib.vel         0.137 s   fib(25) = 75025
bench_loop.vel        0.348 s   sum 2000001000000
bench_maps.vel        0.226 s   keys 500 total 100000 word7 200
bench_matmul.vel      0.115 s   matmul 256x256 x20 mean 256
bench_sort.vel        0.044 s   first 0 last 19999 sum 199990000
bench_strings.vel     0.046 s   len 250000 joined len 99999
bench_tail.vel        0.075 s   tail count 100000
bench_train.vel       0.429 s   train mlp 100 epochs accuracy 0.99609375
```

String append is the big mover since the VM table above
(0.159 s -> 0.046 s on bench_strings; the append loop itself
measured ~10.7x faster in the core round after discarded
assign-op results stopped copying the string). Loop and maps
also improved; matmul/train are within noise of before.

Flow/VM-exotic round measured 2026-12-28, same VM class (best of 3,
`-O2` snapshot build; ratios on this machine are the signal).
Before: flow hand-off parked on a condition variable per value, and
a VM tree-walk subtree (`is`, slice, match, named args) materialized
every local of its function. After: spin-then-park hand-off, and
only referenced locals materialize.

```
bench_flow.vel        0.433 s   flow sum 20000100000   (park-only hand-off: ~3.7 s)
bench_exotic.vel      0.208 s   exotic 200000          (is+slice, 60 locals)
bench_tail.vel        0.074 s   tail count 100000
bench_fib.vel         0.129 s   fib(25) = 75025
bench_loop.vel        0.400 s   sum 2000001000000
```

Micro-benchmarks from the same round: 20,000 flow pulls 398 ms ->
27 ms (~1.4 us/value); 100,000 `i is num` in a 60-local function
1074 ms -> 48 ms (the same as with no extra locals); 100,000
slices in a 60-local function 1295 ms -> 142 ms. A `try` in an
outer frame no longer disables tail calls in deeper frames
(200,000-deep tail recursion under an outer `try` now completes;
it previously hit the 2,000-frame limit).
