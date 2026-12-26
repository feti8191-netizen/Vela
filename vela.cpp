// Vela Programming Language — syntax revision
// A modern, custom, general-purpose language with first-class math support.
// Implemented from scratch in C++17.
//
// Source layout: separate translation units, one per logical module
// under src/ (src/tensor.cpp, src/eval.cpp, src/builtins.cpp, ...),
// sharing declarations through src/vela.hpp. This file is the entry
// unit: parser, module loading, CLI, standalone-app build and main().
// The formatter, name check, LSP and contract check are their own
// units; only their entry points (declared in vela.hpp) are called
// from here. `make` compiles the units to objects in build/ and
// links them; `make -j` builds them in parallel, and touching one
// module recompiles only that unit.
//
// Build:  make            (parallel: make -j)
// Run:    ./vela program.vel
// REPL:   ./vela

#include "src/vela.hpp"
#include "src/parser.hpp"
#include "src/modules.hpp"
#include "src/cli.hpp"
#include "src/build.hpp"
#include "src/main.hpp"
