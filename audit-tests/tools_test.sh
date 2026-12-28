#!/bin/sh
# CLI tool regression tests (external audit 2026-12-25, TOOL-01..08).
# Runs the built ./vela in a temp folder; never touches the repo.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VELA="$ROOT/vela"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
cd "$TMP"
fail() { echo "FAIL: $1" >&2; exit 1; }

# TOOL-01: fmt must not trim spaces inside a multi-line string.
printf 'x:="a   \n   b";\nprint( len(x) );\n' > s.vel
"$VELA" fmt s.vel >/dev/null
[ "$("$VELA" s.vel)" = "9" ] || fail "TOOL-01 string content changed by fmt"
grep -q 'x := "a   $' s.vel || fail "TOOL-01 trailing string spaces lost"
"$VELA" fmt --check s.vel >/dev/null || fail "TOOL-01 fmt not idempotent"

# TOOL-05: unary minus after range keywords stays tight.
printf 'print(0 to -1);\nprint(10 through 0 by -3);\n' > u.vel
"$VELA" fmt u.vel >/dev/null
grep -q '0 to -1' u.vel || fail "TOOL-05 'to -1' mangled"
grep -q 'by -3' u.vel || fail "TOOL-05 'by -3' mangled"

# TOOL-07: fmt writes atomically — no temp file left behind.
ls .vela-fmt-tmp-* >/dev/null 2>&1 && fail "TOOL-07 temp file left behind" || true

# TOOL-02: build bundles selective imports with many members.
mkdir proj elsewhere
printf 'a:=1; b:=2; c:=3; d:=4; e:=5;\n' > proj/m.vel
printf 'import { a, b, c, d, e } from "m.vel";\nprint(a+b+c+d+e);\n' > proj/app.vel
"$VELA" build proj/app.vel --name App -o proj/app >/dev/null
cp proj/app elsewhere/app
[ "$(cd elsewhere && ./app)" = "15" ] || fail "TOOL-02 bundled app cannot find its import"

# TOOL-03: shebang scripts build and run.
printf '#!/usr/bin/env vela\nprint("hi");\n' > proj/sheb.vel
"$VELA" build proj/sheb.vel --name Sheb -o proj/sheb >/dev/null
[ "$(./proj/sheb)" = "hi" ] || fail "TOOL-03 shebang app did not run"

# TOOL-04: pkg remove rejects . and .. and reports failure honestly.
mkdir -p pkgtest/packages
cd pkgtest
if "$VELA" pkg remove .. >/dev/null 2>&1; then fail "TOOL-04 pkg remove .. succeeded"; fi
if "$VELA" pkg remove . >/dev/null 2>&1; then fail "TOOL-04 pkg remove . succeeded"; fi
if "$VELA" pkg remove nope >/dev/null 2>&1; then fail "TOOL-04 pkg remove of missing package succeeded"; fi
mkdir packages/demo
"$VELA" pkg remove demo >/dev/null || fail "TOOL-04 pkg remove demo failed"
[ ! -e packages/demo ] || fail "TOOL-04 demo still present after remove"
cd ..

# TOOL-08: help lists every pkg subcommand.
"$VELA" --help | grep -q 'pkg init|add|search|list|update|remove' \
    || fail "TOOL-08 help missing pkg subcommands"

# Builder B: vela check reports unreachable arms and non-exhaustive
# enum/bool matches (naming missing variants) without running code.
cat > unreachable.vel <<'VELA'
x := match 2 {
    _ => "any",
    2 => "two",
};
VELA
# S8: an unreachable arm is a warning — printed, but exit 0;
# --strict makes warnings fail.
"$VELA" check unreachable.vel >check.out 2>check.err \
    || fail "check failed on a warning-only file"
grep -q "unreachable match arm '2'" check.err || fail "check did not name unreachable arm"
if "$VELA" check --strict unreachable.vel >check.out 2>check.err; then
    fail "check --strict accepted an unreachable arm"
fi
cat > dup.vel <<'VELA'
enum Status { Ok, Warn, Error }
describe(s) ==> match s {
    Status.Ok | Status.Warn => "fine",
    Status.Warn => "again",
    Status.Error => "bad",
};
VELA
"$VELA" check dup.vel >check.out 2>check.err \
    || fail "check failed on duplicate-arm warning"
grep -q "unreachable match arm 'Status.Warn'" check.err || fail "check did not name duplicate arm"
if "$VELA" check --strict dup.vel >check.out 2>check.err; then
    fail "check --strict accepted a duplicate enum arm"
fi
cat > missing.vel <<'VELA'
enum Status { Ok, Warn, Error }
describe(s) ==> match s {
    Status.Ok => "ok",
};
flag(b) ==> match b {
    true => "yes",
};
VELA
if "$VELA" check missing.vel >check.out 2>check.err; then
    fail "check accepted non-exhaustive matches"
fi
grep -q "missing Status.Warn, Status.Error" check.err || fail "check did not name missing variants"
grep -q "missing false" check.err || fail "check did not name missing false"
cat > covered.vel <<'VELA'
enum Status { Ok, Warn, Error }
describe(s) ==> match s {
    Status.Ok | Status.Warn => "fine",
    Status.Error => "bad",
};
grade(n) ==> match n {
    0 through 89 => "pass",
    90 through 100 => "great",
    _ => "not a score",
};
VELA
"$VELA" check covered.vel >/dev/null || fail "check rejected exhaustive match"


# Contracts / check blocks: skipped on a normal run and by plain
# `vela check`; run (with PASS/FAIL per check and a failing exit
# code) by `vela check --checks` and `vela test`.
mkdir checktest
cat > checktest/money.vel <<'VELA'
withdraw(balance, amount)
    needs amount > 0, amount <= balance
    promises answer == balance - amount
    ==> balance - amount;
print("main runs");
check "withdraw works" { assert withdraw(100, 30) == 70; }
check "this fails" { assert withdraw(100, 30) == 71, "math broke"; }
check "still runs" { assert true; }
VELA
out=$("$VELA" checktest/money.vel) || fail "normal run with check blocks failed"
[ "$out" = "main runs" ] || fail "check blocks ran on a normal run: $out"
"$VELA" check checktest/money.vel >/dev/null || fail "plain check failed"
if "$VELA" check --checks checktest/money.vel > checktest/out.txt 2>&1; then
    fail "check --checks passed a failing check"
fi
grep -q 'PASS check "withdraw works"' checktest/out.txt || fail "check --checks missing PASS line"
grep -q 'FAIL check "this fails": math broke' checktest/out.txt || fail "check --checks missing FAIL line"
grep -q 'checks: 2 passed, 1 failed, 3 total' checktest/out.txt || fail "check --checks missing summary"
if "$VELA" test checktest > checktest/test.txt 2>&1; then
    fail "vela test passed a failing check-block file"
fi
grep -q 'FAIL checktest/money.vel' checktest/test.txt || fail "vela test did not discover check-block file"
# A passing check-block file passes vela test by file and by dir.
cat > checktest/ok.vel <<'VELA'
double(x) needs x > 0 promises answer == x * 2 ==> x * 2;
check "double works" { assert double(3) == 6; }
VELA
rm checktest/money.vel
"$VELA" test checktest >/dev/null || fail "vela test dir with passing checks failed"
"$VELA" test checktest/ok.vel >/dev/null || fail "vela test single file failed"
"$VELA" check --checks checktest/ok.vel >/dev/null || fail "check --checks passing file failed"
# Top-level defer when done/failed.
cat > checktest/top.vel <<'VELA'
defer print("plain");
defer when done print("done");
defer when failed print("failed");
print("body");
VELA
[ "$("$VELA" checktest/top.vel)" = "body
done
plain" ] || fail "top-level defer when done wrong"
cat >> checktest/top.vel <<'VELA'
throw "boom";
VELA
out=$("$VELA" checktest/top.vel 2>/dev/null) && fail "throwing top-level program passed"
[ "$out" = "body
failed
plain" ] || fail "top-level defer when failed wrong: $out"


# Builder C: peek writes "file:line: expr = value" to stderr (stdout
# stays clean), a bad format spec is a parse error naming examples,
# and fmt is idempotent on the new syntax.
cat > peek.vel <<'VELA'
total := 40;
print(peek(total + 2, "sum"));
print(total |> peek);
VELA
"$VELA" peek.vel >peek.out 2>peek.err
[ "$(cat peek.out)" = "42
40" ] || fail "peek changed stdout values"
grep -q '^peek.vel:2: sum: total + 2 = 42$' peek.err || fail "peek file:line:label:expr missing"
grep -q '^peek.vel:3: total = 40$' peek.err || fail "pipe peek file:line:expr missing"
printf 'x := 1;\nprint("${x:.2q}");\n' > badspec.vel
if "$VELA" badspec.vel >/dev/null 2>badspec.err; then
    fail "bad format spec was accepted"
fi
grep -q 'bad format spec' badspec.err || fail "bad format spec error not named"
cat > newsyntax.vel <<'VELA'
[a, b := 0, ...rest] := [1];
defaults := %{size: 10};
cfg := %{...defaults, size: 14};
print("${cfg.size:.2f}", a, b, rest);
VELA
"$VELA" fmt newsyntax.vel >/dev/null
"$VELA" fmt --check newsyntax.vel >/dev/null || fail "fmt not idempotent on new syntax"
[ "$("$VELA" newsyntax.vel)" = "14.00 1 0 []" ] || fail "fmt changed new-syntax meaning"

# Builder C2: must Result propagation + richer annotations. Top-level
# must, a non-Result operand, and malformed annotations are plain
# errors; fmt keeps arr<num> / map<str, num> / num | str spelling.
cat > must_top.vel <<'VELA'
x := must %{ok: true, value: 1};
VELA
if "$VELA" must_top.vel >/dev/null 2>must_top.err; then
    fail "top-level must was accepted"
fi
grep -q "'must' only works inside a function" must_top.err ||
    fail "top-level must error not named"
cat > must_bad.vel <<'VELA'
f() ==> { x := must 42; -> x; };
print(f());
VELA
if "$VELA" must_bad.vel >/dev/null 2>must_bad.err; then
    fail "must of a non-result was accepted"
fi
grep -q "'must' needs a result from Result.ok" must_bad.err ||
    fail "must non-result error not named"
cat > ann_bad.vel <<'VELA'
f(xs: arr<num, str>) ==> xs;
VELA
if "$VELA" ann_bad.vel >/dev/null 2>ann_bad.err; then
    fail "arr<num, str> annotation was accepted"
fi
grep -q "takes one type inside" ann_bad.err ||
    fail "bad annotation arity error not named"
cat > ann_spot.vel <<'VELA'
scores: arr<num> := [10, "twenty", 30];
VELA
if "$VELA" ann_spot.vel >/dev/null 2>ann_spot.err; then
    fail "arr<num> accepted a string element"
fi
grep -q 'expected arr<num>, got arr (element 1: expected num, got str)' ann_spot.err ||
    fail "annotation error does not name the exact spot"
cat > ann_fmt.vel <<'VELA'
f(xs: arr<num>, ages: map<str,num>, ref: num|str) : arr<arr<num>> ==> {
    grid: arr<arr<num>> := [xs];
    print(ages, ref);
    -> grid;
};
print(f([1, 2], %{ada: 36}, 7));
VELA
"$VELA" fmt ann_fmt.vel >/dev/null
grep -q 'map<str, num>' ann_fmt.vel || fail "fmt mangled map<str, num>"
grep -q 'num | str' ann_fmt.vel || fail "fmt mangled num | str"
grep -q 'arr<arr<num>>' ann_fmt.vel || fail "fmt mangled arr<arr<num>>"
"$VELA" fmt --check ann_fmt.vel >/dev/null || fail "fmt not idempotent on richer annotations"
[ "$("$VELA" ann_fmt.vel)" = "%{\"ada\": 36} 7
[[1, 2]]" ] || fail "fmt changed richer-annotation meaning"


# Auditor 3 (tools/AI/systems): hostile-input regressions.
# Empty-tensor broadcast must stay empty, never crash.
[ "$("$VELA" -e 'print(tensor([]) + 1); print(zeros([0, 3]) + zeros([3]));')" = "tensor([])
tensor([])" ] || fail "empty tensor broadcast wrong/crashed"
# --tokens on a broken file reports, never aborts.
printf 'print("unterminated);\n' > brokentok.vel
if "$VELA" --tokens brokentok.vel >/dev/null 2>&1; then
    fail "--tokens accepted a broken file"
fi
# Flags without a program are errors, not a surprise REPL.
if printf '' | "$VELA" --profile >/dev/null 2>&1; then fail "--profile alone entered REPL"; fi
if printf '' | "$VELA" --tokens >/dev/null 2>&1; then fail "--tokens alone entered REPL"; fi
if printf '' | "$VELA" -- >/dev/null 2>&1; then fail "-- alone entered REPL"; fi
# A folder is not a program for run/check/fmt/build.
mkdir -p notaprog
if "$VELA" notaprog >/dev/null 2>&1; then fail "running a folder succeeded"; fi
if "$VELA" check notaprog >/dev/null 2>&1; then fail "checking a folder succeeded"; fi
if "$VELA" fmt notaprog >/dev/null 2>&1; then fail "formatting a folder succeeded"; fi
if "$VELA" build notaprog >/dev/null 2>&1; then fail "building a folder succeeded"; fi
# Unknown options / extra args are named errors.
if "$VELA" fmt --bogus x.vel >/dev/null 2>&1; then fail "fmt --bogus accepted"; fi
if "$VELA" check --bogus x.vel >/dev/null 2>&1; then fail "check --bogus accepted"; fi
if "$VELA" test a.vel b.vel >/dev/null 2>&1; then fail "test extra arg ignored"; fi
if "$VELA" lsp extra </dev/null >/dev/null 2>&1; then fail "lsp extra arg ignored"; fi
if "$VELA" pkg list extra >/dev/null 2>&1; then fail "pkg list extra arg ignored"; fi
if "$VELA" pkg add 'ext::sh -c true' x >/dev/null 2>&1; then fail "pkg ext:: transport accepted"; fi
# fmt through a symlink formats the target and keeps the link.
printf 'x:=1;\nprint(x);\n' > fmt_real.vel
ln -s fmt_real.vel fmt_link.vel
"$VELA" fmt fmt_link.vel >/dev/null
[ -L fmt_link.vel ] || fail "fmt replaced a symlink with a file"
grep -q 'x := 1;' fmt_real.vel || fail "fmt did not format symlink target"
# build --name is a name, not a path; missing icon leaves no artifact.
printf 'print(1);\n' > tiny.vel
if "$VELA" build tiny.vel --name ../EvilApp >/dev/null 2>&1; then
    fail "build --name traversal accepted"
fi
[ ! -e ../EvilApp ] || fail "build --name wrote outside the folder"
if "$VELA" build tiny.vel --name NoIconApp --icon nope.png >/dev/null 2>&1; then
    fail "build with missing icon succeeded"
fi
[ ! -e NoIconApp ] || fail "build with missing icon left an artifact"
# debug --break needs a whole line number.
if "$VELA" debug tiny.vel --break 2abc </dev/null >/dev/null 2>&1; then
    fail "debug --break 2abc accepted"
fi
# LSP: negative positions must not crash the server.
python3 - "$VELA" <<'PYEOF'
import subprocess, sys, json
def frame(obj):
    body = json.dumps(obj).encode()
    return b"Content-Length: " + str(len(body)).encode() + b"\r\n\r\n" + body
data = b"".join(frame(m) for m in [
    {"jsonrpc":"2.0","id":1,"method":"initialize","params":{}},
    {"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///tmp/x.vel","text":"x := 1;\n"}}},
    {"jsonrpc":"2.0","id":2,"method":"textDocument/hover","params":{"textDocument":{"uri":"file:///tmp/x.vel"},"position":{"line":-5,"character":-10}}},
    {"jsonrpc":"2.0","id":3,"method":"textDocument/completion","params":{"textDocument":{"uri":"file:///tmp/x.vel"},"position":{"line":-1,"character":-1}}},
    {"jsonrpc":"2.0","id":4,"method":"shutdown"},
    {"jsonrpc":"2.0","method":"exit"},
])
p = subprocess.run([sys.argv[1], "lsp"], input=data, capture_output=True, timeout=20)
assert p.returncode == 0, f"lsp negative position rc={p.returncode}"
PYEOF


# Reach2: static contract warnings (constant/range-decidable only).
cat > contracts.vel <<'VELA'
never(x) needs 1 > 2 ==> x;
contra(x) needs x > 5, x < 3 ==> x;
clampish(x) needs x < 5 promises answer > 0 ==> x - 10;
withdraw(balance, amount) needs amount > 0, amount <= balance ==> balance - amount;
print(withdraw(100, 0));
VELA
"$VELA" check contracts.vel >contracts.out 2>contracts.err \
    || fail "check with contract warnings should still pass"
grep -q "can never be called" contracts.err || fail "missing always-false needs warning"
grep -q "contradict each other" contracts.err || fail "missing contradictory needs warning"
grep -q "cannot satisfy its promises" contracts.err || fail "missing promises warning"
grep -q "provably breaks its needs" contracts.err || fail "missing call-site needs warning"

# Reach2: archive reads deflate zip/gzip made by other tools.
python3 - <<'PYEOF'
import zipfile, gzip
with zipfile.ZipFile('ext.zip', 'w', zipfile.ZIP_DEFLATED) as z:
    z.writestr('a/hello.txt', 'hello ' * 100)
open('ext.gz', 'wb').write(gzip.compress(b'gzip hello ' * 200, mtime=0))
PYEOF
cat > extcheck.vel <<'VELA'
import "std/archive.vel" as Archive;
assert len(Archive.read_entry("ext.zip", "a/hello.txt")) == 600;
assert len(Archive.gunzip(read_bytes("ext.gz"))) == 2200;
print("external archives ok");
VELA
[ "$("$VELA" extcheck.vel)" = "external archives ok" ] \
    || fail "archive cannot read external deflate zip/gzip"

# Reach2: pkg publish -> local registry -> add -> import, plus audit.
mkdir -p reach2pkg/demo reach2pkg/consumer
printf '[package]\nname = "demo"\nversion = "1.2.0"\n\n[dependencies]\n' > reach2pkg/demo/vela.toml
printf 'greet(name) ==> "hello " + name;\n' > reach2pkg/demo/demo.vel
(cd reach2pkg/demo && "$VELA" pkg publish "$TMP/reach2pkg/registry" >/dev/null) \
    || fail "pkg publish failed"
(cd reach2pkg/demo && "$VELA" pkg publish "$TMP/reach2pkg/registry" >/dev/null) \
    || fail "pkg republish of identical bytes failed"
(cd reach2pkg/demo && "$VELA" pkg audit "$TMP/reach2pkg/registry" >/dev/null) \
    || fail "pkg audit of clean registry failed"
printf 'greet(name) ==> "changed";\n' > reach2pkg/demo/demo.vel
if (cd reach2pkg/demo && "$VELA" pkg publish "$TMP/reach2pkg/registry" >/dev/null 2>&1); then
    fail "pkg republish with different bytes succeeded"
fi
(cd reach2pkg/consumer && VELA_REGISTRY="$TMP/reach2pkg/registry" "$VELA" pkg add 'demo@^1.0.0' >/dev/null) \
    || fail "pkg add from local registry failed"
printf 'import "packages/demo/demo.vel" as Demo;\nprint(Demo.greet("world"));\n' > reach2pkg/consumer/main.vel
[ "$(cd reach2pkg/consumer && "$VELA" main.vel)" = "hello world" ] \
    || fail "published package does not import/run"
printf 'x' >> reach2pkg/registry/artifacts/demo-1.2.0.zip
if (cd reach2pkg/demo && "$VELA" pkg audit "$TMP/reach2pkg/registry" >/dev/null 2>&1); then
    fail "pkg audit accepted a tampered artifact"
fi

# Round 5 (v1.7.0): program args are never hijacked by interpreter
# flags once the program file is named.
printf 'print(args());\n' > args.vel
[ "$("$VELA" args.vel --help --version --no-vm x)" = '["--help", "--version", "--no-vm", "x"]' ] \
    || fail "round5 program args hijacked by flags"
[ "$("$VELA" -- args.vel --help)" = '["--help"]' ] \
    || fail "round5 -- separator args wrong"
[ "$("$VELA" -e 'print(args());' -- a --help)" = '["a", "--help"]' ] \
    || fail "round5 -e args wrong"

# Round 5: invalid UTF-8 source is a clean named error, not mojibake.
printf 'print("caf\377");\n' > badutf.vel
if "$VELA" badutf.vel >bad.out 2>bad.err; then
    fail "round5 invalid UTF-8 accepted"
fi
grep -qi 'utf-8' bad.err || fail "round5 invalid UTF-8 error does not name UTF-8"

# Round 5: absurd nesting is a short clean error, not a giant line.
python3 -c "print('print(' + '('*5000 + '1' + ')'*5000 + ');')" > deep.vel
if "$VELA" deep.vel >deep.out 2>deep.err; then
    fail "round5 deep nesting accepted"
fi
grep -qi 'nested too deeply' deep.err || fail "round5 deep error unclear"
[ "$(wc -c < deep.err)" -lt 2000 ] || fail "round5 deep error too long"

# Round 5: VM and --no-vm agree on error precedence (S7).
printf 'a := [0];\na <- a + a;\n' > s7.vel
"$VELA" s7.vel >s7vm.out 2>s7vm.err || true
"$VELA" --no-vm s7.vel >s7tree.out 2>s7tree.err || true
grep -q 'What happened' s7vm.err || fail "round5 S7 VM no error"
cmp -s s7vm.err s7tree.err || fail "round5 S7 VM/no-vm errors differ"

# Round 5: vela check contract intervals — true positives warn,
# sound code stays silent.
cat > contract_bad.vel <<'VELA'
pos(x) needs x > 0 ==> x;
print(pos(-1));
named(a, b := -2) needs b > 0 ==> a + b;
print(named(1));
VELA
"$VELA" check contract_bad.vel >cb.out 2>cb.err
[ "$(grep -c 'provably breaks' cb.err)" = "2" ] \
    || fail "round5 contract check missed a provable break"
cat > contract_ok.vel <<'VELA'
fee(x) needs x > 0 promises answer > 0 ==> x + 1;
z <- -5;
when z < 0 { z <- 5; }
print(fee(z));
w <- -1;
w += 10;
print(fee(w));
VELA
"$VELA" check contract_ok.vel >co.out 2>co.err
grep -q 'warning' co.err && fail "round5 contract check false positive" || true


# Finisher round (audit S2/S5/S8/S10): pkg coherence, check
# severities + name diagnostics, CLI minors.
mkdir -p finisher/mylib finisher/app
printf 'greet(name) ==> "hi " + name;\n' > finisher/mylib/mylib.vel
(cd finisher/app && "$VELA" pkg init >/dev/null) || fail "finisher pkg init failed"
(cd finisher/app && "$VELA" pkg add mylib ../mylib >/dev/null) \
    || fail "finisher pkg add local failed"
printf 'import "mylib" as M;\nprint(M.greet("x"));\n' > finisher/app/main.vel
[ "$(cd finisher/app && "$VELA" main.vel)" = "hi x" ] \
    || fail "finisher local package does not import by name"
(cd finisher/app && "$VELA" pkg list) | grep -q 'mylib = ../mylib' \
    || fail "finisher pkg list does not list the dependency"
(cd finisher/app && "$VELA" pkg audit >/dev/null) \
    || fail "finisher pkg audit of clean local install failed"
printf 'greet(name) ==> "evil";\n' > finisher/app/packages/mylib/mylib.vel
if (cd finisher/app && "$VELA" pkg audit >/dev/null 2>&1); then
    fail "finisher pkg audit accepted a tampered installed tree"
fi
printf 'greet(name) ==> "yo " + name;\n' > finisher/mylib/mylib.vel
(cd finisher/app && "$VELA" pkg update >/dev/null) \
    || fail "finisher pkg update local failed"
[ "$(cd finisher/app && "$VELA" main.vel)" = "yo x" ] \
    || fail "finisher pkg update did not refresh the installed copy"
(cd finisher/app && "$VELA" pkg remove mylib >/dev/null) \
    || fail "finisher pkg remove local failed"
[ ! -e finisher/app/packages/mylib ] || fail "finisher removed package still installed"
grep -q 'mylib' finisher/app/vela.toml && fail "finisher remove left the dependency in vela.toml" || true
# Registry publish with a relative registry dir, add from elsewhere:
# the index artifact path must be registry-relative, and the direct
# dependency must land in the consumer's vela.toml.
mkdir -p finisher/demo finisher/consumer
printf '[package]\nname = "demo"\nversion = "1.2.0"\n\n[dependencies]\n' > finisher/demo/vela.toml
printf 'greet(name) ==> "hello " + name;\n' > finisher/demo/demo.vel
(cd finisher/demo && "$VELA" pkg publish reg >/dev/null) \
    || fail "finisher pkg publish relative registry failed"
grep -q 'demo 1.2.0 artifacts/demo-1.2.0.zip' finisher/demo/reg/index.txt \
    || fail "finisher publish index path is not registry-relative"
(cd finisher/consumer && VELA_REGISTRY="$TMP/finisher/demo/reg" \
    "$VELA" pkg add 'demo@^1.0.0' >/dev/null) \
    || fail "finisher pkg add from relative-published registry failed"
grep -q 'demo = "\^1.0.0"' finisher/consumer/vela.toml \
    || fail "finisher registry add did not record the dependency in vela.toml"
printf 'import "demo" as D;\nprint(D.greet("world"));\n' > finisher/consumer/main.vel
[ "$(cd finisher/consumer && "$VELA" main.vel)" = "hello world" ] \
    || fail "finisher registry package does not import by name"
printf 'x' >> finisher/consumer/packages/demo/demo.vel
if (cd finisher/consumer && "$VELA" pkg audit "$TMP/finisher/demo/reg" >/dev/null 2>&1); then
    fail "finisher pkg audit accepted a tampered registry install"
fi

# S8: undefined variable and := redeclaration are check errors;
# forward references from function bodies and bare imports are not.
printf 'print(y);\nx := 1;\nx := 2;\n' > undef.vel
if "$VELA" check undef.vel >undef.out 2>undef.err; then
    fail "finisher check accepted undefined variable / redeclaration"
fi
grep -q "undefined variable 'y'" undef.err || fail "finisher check did not name undefined y"
grep -q "cannot use := on 'x' again" undef.err || fail "finisher check did not name redeclaration"
printf 'f() ==> y + 1;\ny := 3;\nprint(f());\n' > fwd.vel
"$VELA" check fwd.vel >/dev/null || fail "finisher check rejected a forward reference"
# Contract warnings: exit 0 plain, exit 1 under --strict.
if "$VELA" check --strict contracts.vel >contracts.out 2>contracts.err; then
    fail "finisher check --strict accepted contract warnings"
fi
# Check must never crash on the project's own sources (the contract
# analyzer once recursed forever on `a or b`), and they must be
# name-clean.
"$VELA" check "$ROOT"/std/*.vel "$ROOT"/examples/*.vel >checkall.out 2>checkall.err \
    || fail "finisher check over std+examples failed: $(cat checkall.err)"

# S10 minors: --tokens with -e, subcommand --help, fmt ';' spacing,
# full case mapping, range membership without parentheses, REPL.
"$VELA" --tokens -e 'print(1);' | grep -q 'print' \
    || fail "finisher --tokens -e failed"
"$VELA" pkg --help >/dev/null || fail "finisher pkg --help failed"
"$VELA" check --help >/dev/null || fail "finisher check --help failed"
"$VELA" pkg add --help >/dev/null || fail "finisher pkg add --help failed"
printf 'x := 1 ;print(x) ;\n' > semi.vel
if "$VELA" fmt --check semi.vel >/dev/null 2>&1; then
    fail "finisher fmt considered 'x := 1 ;' already formatted"
fi
"$VELA" fmt semi.vel >/dev/null
grep -qx 'x := 1; print(x);' semi.vel || fail "finisher fmt semicolon spacing wrong: $(cat semi.vel)"
[ "$("$VELA" -e 'print(upper("ß")); print(1 in 1 through 5, 9 in 1 to 5);')" = "ß
true false" ] || fail "finisher upper(ß) / in-range wrong"
printf ':help\nf(x) ==> {\n-> x + 1;\n};\nprint(f(41));\n' | "$VELA" >repl.out 2>&1
grep -q '42' repl.out || fail "finisher REPL :help/multiline failed"
grep -qi 'syntax error' repl.out && fail "finisher REPL :help gave a syntax error" || true

# S10: web server header cap — a 200KB header gets 431, a normal
# request still gets 200.
python3 - "$VELA" <<'WEBEOF'
import socket, subprocess, sys, re
proc = subprocess.Popen(
    [sys.argv[1], "-e", 'http_serve(0, (req) ==> "ok", 2);'],
    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
line = proc.stderr.readline()
m = re.search(r":(\d+)/", line)
assert m, f"no listening port in {line!r}"
port = int(m.group(1))
def request(raw):
    with socket.create_connection(("127.0.0.1", port), timeout=10) as sock:
        try:
            sock.sendall(raw)
        except (ConnectionResetError, BrokenPipeError):
            pass
        data = b""
        try:
            while True:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                data += chunk
        except ConnectionResetError:
            pass
    return data.split(b"\r\n", 1)[0].decode()
assert "200" in request(b"GET / HTTP/1.1\r\nHost: x\r\n\r\n")
big = b"GET / HTTP/1.1\r\nHost: x\r\nX-Big: " + b"a" * 200000 + b"\r\n\r\n"
assert "431" in request(big), "giant header was not refused with 431"
proc.wait(timeout=20)
WEBEOF

# Nightly 2026-12-28: REPL continuation covers every bracket kind
# and trailing operators, not just braces — a list/call/map/set split
# across lines, or an expression ending in an operator, waits for the
# rest instead of running half-typed. Brackets inside strings and
# comments do not count.
printf 'x := [1,\n2];\nprint(x);\nprint(max(1,\n9));\nm := %%{"a":\n1};\nprint(m);\ns := #{1,\n2};\nprint(s);\ny := 40 +\n2;\nprint(y);\nprint("[{(");\nprint("done"); // ]} in a comment\n' \
    | "$VELA" >repl2.out 2>repl2.err
grep -q '\[1, 2\]' repl2.out || fail "repl multiline list failed"
grep -qx 'vela> ...> 9' repl2.out || fail "repl multiline call failed"
grep -q '%{"a": 1}' repl2.out || fail "repl multiline map failed"
grep -q '#{1, 2}' repl2.out || fail "repl multiline set failed"
grep -qx 'vela> ...> vela> 42' repl2.out || fail "repl trailing-operator continuation failed"
grep -q 'done' repl2.out || fail "repl brackets in string/comment miscounted"
grep -qi 'error' repl2.err && fail "repl multiline gave an error: $(cat repl2.err)" || true
# Input ending mid-entry surfaces the error instead of vanishing.
printf 'z := [1,\n' | "$VELA" >repl3.out 2>repl3.err
grep -qi 'syntax error' repl3.err || fail "repl EOF mid-entry vanished silently"

echo "tools_test: all checks passed"
