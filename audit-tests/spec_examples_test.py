#!/usr/bin/env python3
"""Run every ```vela example in SPEC.md as a program (rec. 10).

The SPEC is the contract; an example that no longer runs is spec /
implementation drift and must fail the gate, not surprise a reader.
Each block runs in its own temp directory (examples may write files,
e.g. save_art) with no stdin and a timeout.

A block that is deliberately not a runnable program must say so on
the line before the fence:

    <!-- spec-test: skip -->          fragment / placeholder only
    <!-- spec-test: expect-error -->  must fail (error examples)

Anything else must exit 0. Skips are counted and printed, so they
cannot accumulate silently.
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VELA = os.path.join(ROOT, "vela")
SPEC = os.path.join(ROOT, "SPEC.md")
MIN_EXAMPLES = 20  # extraction breaking must fail, not pass vacuously


def extract(text):
    lines = text.splitlines()
    blocks = []
    i = 0
    while i < len(lines):
        if lines[i].strip() == "```vela":
            start = i + 1  # 1-based line of the fence
            body = []
            i += 1
            while i < len(lines) and lines[i].strip() != "```":
                body.append(lines[i])
                i += 1
            marker = ""
            for j in range(max(0, start - 3), start - 1):
                m = re.search(r"spec-test:\s*(skip|expect-error)", lines[j])
                if m:
                    marker = m.group(1)
            blocks.append((start, "\n".join(body) + "\n", marker))
        i += 1
    return blocks


def main():
    with open(SPEC, encoding="utf-8") as fh:
        blocks = extract(fh.read())
    if len(blocks) < MIN_EXAMPLES:
        print(f"FAIL spec_examples: only {len(blocks)} ```vela blocks "
              f"found in SPEC.md (expected at least {MIN_EXAMPLES})",
              file=sys.stderr)
        return 1
    ran = skipped = expected_errors = 0
    failures = []
    for line, body, marker in blocks:
        if marker == "skip":
            skipped += 1
            continue
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "example.vel")
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(body)
            try:
                proc = subprocess.run(
                    [VELA, path], cwd=tmp, stdin=subprocess.DEVNULL,
                    capture_output=True, text=True, timeout=15)
            except subprocess.TimeoutExpired:
                failures.append((line, "timed out after 15s"))
                continue
        if marker == "expect-error":
            expected_errors += 1
            if proc.returncode == 0:
                failures.append((line, "marked expect-error but exited 0"))
        else:
            ran += 1
            if proc.returncode != 0:
                out = (proc.stdout + proc.stderr).strip()
                failures.append((line, f"exit {proc.returncode}: {out[:600]}"))
    for line, why in failures:
        print(f"FAIL spec_examples: SPEC.md:{line}: {why}", file=sys.stderr)
    print(f"spec_examples: {ran} ran, {expected_errors} expected-error, "
          f"{skipped} skipped, {len(failures)} failed "
          f"({len(blocks)} ```vela blocks)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
