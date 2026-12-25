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
if "$VELA" check unreachable.vel >check.out 2>check.err; then
    fail "check accepted an unreachable arm"
fi
grep -q "unreachable match arm '2'" check.err || fail "check did not name unreachable arm"
cat > dup.vel <<'VELA'
enum Status { Ok, Warn, Error }
describe(s) ==> match s {
    Status.Ok | Status.Warn => "fine",
    Status.Warn => "again",
    Status.Error => "bad",
};
VELA
if "$VELA" check dup.vel >check.out 2>check.err; then
    fail "check accepted a duplicate enum arm"
fi
grep -q "unreachable match arm 'Status.Warn'" check.err || fail "check did not name duplicate arm"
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

echo "tools_test: all checks passed"
