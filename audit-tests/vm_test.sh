#!/bin/sh
# Bytecode VM gate: the VM suite under both engines, flag/env
# switching, then the differential comparison (examples subset +
# generated programs, VM vs VELA_VM=0 tree-walk).
set -e
cd "$(dirname "$0")/.."
./vela audit-tests/vm_suite.vel
VELA_VM=0 ./vela audit-tests/vm_suite.vel
./vela --vm audit-tests/vm_suite.vel > /dev/null
./vela --no-vm audit-tests/vm_suite.vel > /dev/null
VELA_VM=1 ./vela -e 'print("vm env ok");' | grep -q "vm env ok"
./vela --vm -e 'print("vm flag ok");' | grep -q "vm flag ok"
python3 audit-tests/vm_diff.py ./vela
echo "vm_test: ok"
