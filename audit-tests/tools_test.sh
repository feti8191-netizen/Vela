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

echo "tools_test: all checks passed"
