#!/usr/bin/env python3
"""Docs-count gate (audit S5): recount modules, public std functions,
numbered examples and the version from source/binary, and fail if the
docs drift from them again.

Public functions are counted the way a user sees them: import each
std module and count its namespace keys (private `_` helpers excluded).
"""
import ast
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VELA = os.path.join(ROOT, "vela")


def fail(msg):
    print(f"FAIL docs_check: {msg}", file=sys.stderr)
    sys.exit(1)


def main():
    version = subprocess.run([VELA, "--version"], capture_output=True,
                             text=True, timeout=30).stdout.strip()
    if not version.startswith("Vela "):
        fail(f"unexpected --version output: {version!r}")
    version = version.split()[1]

    modules = sorted(glob.glob(os.path.join(ROOT, "std", "*.vel")))
    exports = 0
    for path in modules:
        rel = os.path.relpath(path, ROOT)
        proc = subprocess.run(
            [VELA, "-e", f'import "{rel}" as M; print(keys(M));'],
            cwd=ROOT, capture_output=True, text=True, timeout=60)
        if proc.returncode != 0:
            fail(f"cannot import {rel}: {proc.stderr.strip()}")
        exports += len(ast.literal_eval(proc.stdout.strip()))

    numbered = [p for p in glob.glob(os.path.join(ROOT, "examples", "*.vel"))
                if os.path.basename(p)[0].isdigit()]

    docs = {}
    for name in ("README.md", "SPEC.md", "TUTORIAL.md", "ROADMAP.md",
                 os.path.join("examples", "README.md")):
        with open(os.path.join(ROOT, name), encoding="utf-8") as fh:
            docs[name] = fh.read()

    for name in ("README.md", "SPEC.md", "TUTORIAL.md", "ROADMAP.md"):
        if version not in docs[name]:
            fail(f"{name} does not mention version {version}")
        if f"{exports} public functions" not in docs[name]:
            fail(f"{name} does not say '{exports} public functions'")
        if f"{len(modules)}" not in docs[name]:
            fail(f"{name} does not mention {len(modules)} std modules")
    for name in ("README.md", "ROADMAP.md", os.path.join("examples", "README.md")):
        if f"{len(numbered)} numbered" not in docs[name] and \
           f"{len(numbered)}/{len(numbered)} numbered" not in docs[name]:
            fail(f"{name} does not say {len(numbered)} numbered examples")

    # Presence of the right count is not enough: a stale count elsewhere
    # in the same file contradicts it (README once said both 122 and 124
    # numbered examples, 83 and 84 modules). Every count claim of these
    # shapes must equal the recount. Historical counts belong in
    # CHANGELOG.md, which is deliberately not scanned.
    claims = [
        (r"(\d+)\s+numbered\s+(?:example|program)", len(numbered),
         "numbered examples"),
        (r"(\d+)/(\d+)\s+numbered", None, "numbered examples passing"),
        (r"(\d+)\s+(?:standard-library|standard)\s+modules",
         len(modules), "std modules"),
        (r"all\s+(\d+)\s+modules", len(modules), "std modules"),
        (r"(\d+)-module\s+standard\s+library", len(modules), "std modules"),
        (r"(\d+)\s+modules\s+in\s+`std/`", len(modules), "std modules"),
        (r"(\d+)\s+public\s+functions", exports, "public functions"),
    ]
    for name, text in docs.items():
        for pattern, want, label in claims:
            for match in re.finditer(pattern, text):
                got = [int(g) for g in match.groups()]
                expected = [len(numbered)] * len(got) if want is None \
                    else [want]
                if got != expected:
                    fail(f"{name} claims {match.group(0)!r} but recount "
                         f"is {expected} {label}")

    # Every std module is named in SPEC and TUTORIAL tables.
    for path in modules:
        mod = os.path.basename(path)
        for name in ("SPEC.md", "TUTORIAL.md"):
            if f"std/{mod}" not in docs[name]:
                fail(f"{name} never mentions std/{mod}")

    print(f"docs_check: ok (Vela {version}, {len(modules)} modules, "
          f"{exports} public functions, {len(numbered)} numbered examples)")


if __name__ == "__main__":
    main()
