#!/usr/bin/env python3
"""Differential test: bytecode VM vs tree-walker.

Runs a subset of examples/ plus deterministically generated core
programs under both engines (default VM, and VELA_VM=0) and requires
identical stdout, stderr and exit code. Usage: vm_diff.py [vela]
"""
import os
import random
import subprocess
import sys
import tempfile

VELA = sys.argv[1] if len(sys.argv) > 1 else "./vela"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

EXAMPLES = [
    "01_hello.vel", "02_bindings.vel", "03_functions.vel",
    "04_lambdas_pipe.vel", "05_control.vel", "06_until_unless.vel",
    "07_ranges.vel", "08_arrays_slices.vel", "09_destructure.vel",
    "10_maps.vel", "11_records.vel", "12_enums_match.vel",
    "13_errors_defer.vel", "14_closures.vel", "15_math.vel",
    "16_collections.vel", "17_strings.vel", "18_sets.vel",
    "20_bitwise_types.vel", "22_operators.vel", "23_cond_match.vel",
    "25_try_num.vel", "27_enum_data.vel", "28_record_methods.vel",
    "29_tuples.vel", "30_strings_extra.vel", "32_map_repeat.vel",
    "33_multi_return.vel", "36_set_ops.vel", "37_match_default.vel",
    "43_readable_syntax.vel", "44_in_not_times.vel",
    "94_tail_regex.vel", "103_comprehensions.vel",
    "104_record_defaults.vel", "105_literals_and_imports.vel",
    "107_set_snapshots.vel", "110_defaults_spread_format_peek.vel",
    "111_flows.vel",
]


def run(args, env_extra, cwd=ROOT):
    env = dict(os.environ)
    env.update(env_extra)
    r = subprocess.run(args, capture_output=True, text=True, cwd=cwd,
                       env=env, timeout=60)
    return r.returncode, r.stdout, r.stderr


def compare(label, args):
    vm = run(args, {})
    tree = run(args, {"VELA_VM": "0"})
    if vm != tree:
        print(f"DIVERGENCE {label}")
        print(f"  vm:   rc={vm[0]} out={vm[1]!r} err={vm[2]!r}")
        print(f"  tree: rc={tree[0]} out={tree[1]!r} err={tree[2]!r}")
        return False
    return True


def gen_program(rng, idx):
    """A deterministic core-language program: functions, loops,
    closures, collections, try/catch. Prints checkable results."""
    a, b, c = rng.randint(2, 9), rng.randint(3, 12), rng.randint(1, 20)
    lines = [
        f"seed_a := {a};",
        f"seed_b := {b};",
        "acc <- 0;",
        "repeat i from 1 through seed_b {",
        "    when i % seed_a == 0 { acc += i * 2; }",
        "    else { acc += i; }",
        "}",
        "print(\"acc\", acc);",
        "make_step(k) ==> (x) ==> x + k;",
        f"step := make_step({c});",
        "print(\"step\", step(acc));",
        "xs <- [];",
        "repeat i from 0 through seed_b { push(xs, i * i % 17); }",
        "total <- 0;",
        "repeat v in xs { total += v; }",
        "print(\"total\", total, \"len\", len(xs));",
        "counts <- %{};",
        "repeat v in xs {",
        "    key := \"k\" + str(v % 4);",
        "    when key in counts { counts[key] += 1; }",
        "    else { counts[key] <- 1; }",
        "}",
        "print(\"counts\", counts[\"k0\"], counts[\"k1\"], counts[\"k2\"], counts[\"k3\"]);",
        "classify(n) ==> n % 3 == 0 ? \"fizz\" : n % 3 == 1 ? \"one\" : \"two\";",
        "out <- \"\";",
        "repeat i from 1 through 9 { out <- out + classify(i) + \",\"; }",
        "print(out);",
        "try {",
        f"    when seed_a > {a - 1} {{ throw \"boom{idx}\"; }}",
        "    print(\"no throw\");",
        "} catch e {",
        "    print(\"caught\", e);",
        "}",
        "counter() ==> {",
        "    n <- 0;",
        "    -> () ==> { n <- n + 1; -> n; };",
        "};",
        "ctr := counter();",
        "print(\"ctr\", ctr(), ctr(), ctr());",
        "s := #{1, 2, 3, 3, 2};",
        "print(\"set\", len(s), 2 in s, 9 in s);",
        f"print(\"interp ${{seed_a + seed_b}} done\");",
    ]
    return "\n".join(lines) + "\n"


def main():
    ok = True
    n = 0
    for name in EXAMPLES:
        path = os.path.join("examples", name)
        if not os.path.exists(os.path.join(ROOT, path)):
            print(f"skip missing {name}")
            continue
        n += 1
        if not compare(name, [os.path.abspath(VELA), path]):
            ok = False
    rng = random.Random(20261225)
    with tempfile.TemporaryDirectory() as td:
        for i in range(40):
            prog = os.path.join(td, f"gen_{i}.vel")
            with open(prog, "w") as f:
                f.write(gen_program(rng, i))
            n += 1
            if not compare(f"generated {i}", [os.path.abspath(VELA), prog]):
                ok = False
    print(f"vm_diff: {n} programs compared, {'all identical' if ok else 'DIVERGENCES'}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
