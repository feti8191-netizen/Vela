#!/usr/bin/env python3
"""Error-report regression: caret at the failing expression, reserved
and built-in name errors that explain themselves, min/max forms.

Each case runs a small program and checks stderr: the caret must sit
under the named substring of the printed source line (same column in
both printed lines), and the message must contain the expected text.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VELA = os.path.join(ROOT, "vela")
FAILURES = []


def run(src):
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "case.vel")
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(src)
        proc = subprocess.run([VELA, path], cwd=tmp,
                              stdin=subprocess.DEVNULL,
                              capture_output=True, text=True, timeout=15)
    return proc.returncode, proc.stdout, proc.stderr


def check(name, cond, detail=""):
    if not cond:
        FAILURES.append(name)
        print(f"FAIL error_report: {name} {detail}", file=sys.stderr)


def caret_case(name, src, under, *needles):
    code, _out, err = run(src)
    check(name, code != 0, f"(exit {code})")
    lines = err.splitlines()
    src_line = next((l for l in lines if " | " in l and "^" not in l), "")
    caret_line = next((l for l in lines if l.rstrip().endswith("^")), "")
    check(name + " caret", bool(src_line and caret_line) and
          src_line.index(under) == caret_line.index("^"),
          f"(want ^ under {under!r})\n{err}")
    for needle in needles:
        check(name + " msg", needle in err, f"(missing {needle!r})\n{err}")


def ok_case(name, src, expected_out):
    code, out, err = run(src)
    check(name, code == 0 and out.strip() == expected_out,
          f"(exit {code}, out {out.strip()!r}, err {err.strip()[:300]!r})")


def main():
    # Caret at the failing expression, not the line start.
    caret_case("undef", "z <- nope + 1;\n", "nope", "undefined variable 'nope'")
    caret_case("operator", 'x := 1 + "a" * 2;\n', "*", "operator '*'")
    caret_case("vm-undef", "f(a) ==> a + nope;\nprint(f(1));\n", "nope",
               "undefined variable 'nope'")
    caret_case("builtin-call", "print(len(5));\n", "len", "len expects")
    caret_case("index", "xs := [1];\nprint(xs[9]);\n", "xs",
               "index out of bounds")
    caret_case("field", "record P { x: num };\np := new P{x: 1};\n"
                        "print(p.y);\n", "p.y", "has no field 'y'")
    caret_case("parse", "x := 1 + ;\n", ";", "expected a value")
    caret_case("throw", 'throw "boom";\n', "throw", "boom")
    caret_case("tab-indent", "\tz <- nope + 1;\n", "nope",
               "undefined variable 'nope'")
    long_line = "x := " + "1 + " * 60 + "nope;\n"
    caret_case("long-line", long_line, "nope", "undefined variable 'nope'")

    # Reserved words: say reserved, suggest a rename, point at the word.
    for word in ("from", "to", "by", "match", "when", "and", "true"):
        caret_case(f"reserved-{word}", f"{word} := 1;\n", word,
                   f"'{word}' is a reserved word", f"{word}_value",
                   '%{"' + word + '": ...}')
    caret_case("reserved-param", "f(from) ==> from;\n", "from",
               "'from' is a reserved word")
    caret_case("reserved-field", "record R { from: num };\n", "from",
               "'from' is a reserved word")
    caret_case("reserved-dot", "m := %{a: 1};\nprint(m.from);\n", "from",
               "'from' is a reserved word")
    # The symbol form is not the keyword: no reserved-word claim.
    code, _o, err = run("x := && 1;\n")
    check("symbol-and", code != 0 and "reserved word" not in err, err)
    # Quoted map keys may still use reserved words.
    ok_case("reserved-map-key", 'm := %{"from": 7};\nprint(m["from"]);\n', "7")
    ok_case("word-operators", "print(not false, true and false, false or true);\n",
            "true false true")

    # Pre-bound built-in names: not "created with :=".
    for src, name in [("log <- [];\n", "log"),
                      ("INF <- 1;\n", "INF"),
                      ("exp += 1;\n", "exp")]:
        caret_case(f"builtin-{name}-{len(src)}", src, name,
                   f"'{name}' — it is a built-in name", "parameter")
        _c, _o, err = run(src)
        check(f"builtin-{name}-honest", "created with :=" not in err, err)
    # Shadowing fixed, and parameter reuse, still work.
    ok_case("builtin-shadow", "log := [];\nprint(log);\n", "[]")
    ok_case("builtin-local",
            "f() ==> { log <- [1]; push(log, 2); -> log; };\n"
            "print(f(), type(log));\n", "[1, 2] fn")
    ok_case("builtin-param", "f(log) ==> { log <- log + 1; -> log; };\n"
                             "print(f(1));\n", "2")

    # min/max: binary (exact kinds, nan), variadic, and list forms.
    ok_case("minmax-forms",
            "print(max(3, 9), min(3, 9), max(3, 9, 4), min(3, 9, 4),"
            " max([3, 9, 4]), min([3, 9, 4]), max(5),"
            " max(2, 1.5d), type(max(2, 1.5d)),"
            " min(9007199254740993n, 9007199254740992));\n",
            "9 3 9 3 9 3 5 2 num 9007199254740992")
    ok_case("minmax-nan", "print(max(1, sqrt(-1)), max([1, sqrt(-1)]));\n",
            "nan nan")
    caret_case("max-empty", "print(max([]));\n", "max",
               "max of an empty list", "max_of")
    caret_case("max-none", "print(max());\n", "max", "max expects numbers")
    caret_case("max-elem", 'print(max([1, "a"]));\n', "max",
               "element 2 is str")
    caret_case("min-arg", 'print(min("a", 1));\n', "min",
               "argument 1 is str")

    if FAILURES:
        print(f"error_report: {len(FAILURES)} failed", file=sys.stderr)
        return 1
    print("error_report: all cases pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
