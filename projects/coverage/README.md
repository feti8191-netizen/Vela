# Vela line coverage

Measures which executable lines of a Vela program actually ran,
using the interpreter's own debugger (`std/coverage.vel` does
the measuring; `main.vel` here is only the command-line shell).

## Run it

From the repository root, after `make`:

```bash
./vela projects/coverage/main.vel <file.vel> [vela-binary]
```

```text
$ ./vela projects/coverage/main.vel /tmp/covprobe2.vel
/tmp/covprobe2.vel: 3/4 lines covered (75%)
uncovered:
  3: print("big");
```

## Exit codes (so it can gate a script)

- `0` — 100% of executable lines covered
- `1` — some executable line never ran (listed in the report)
- `2` — usage error (no file given)

If the measured program itself exits non-zero, that status is
reported in a note and the coverage gathered up to the crash is
still shown — partial truth, not a fake clean run.

Set `VELA_BIN` (or pass the binary as the second argument) when
`./vela` is not the binary to measure with — for example to
measure under the sanitizer build: `./vela projects/coverage/main.vel prog.vel ./vela-asan`.
