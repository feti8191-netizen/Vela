// Vela Programming Language — syntax revision
// A modern, custom, general-purpose language with first-class math support.
// Implemented from scratch in C++17.
//
// Source layout (QA-03): the interpreter lives in logical section
// modules under src/, included here in dependency order as one
// translation unit (unity build). The modules are a move-only
// partition of the former single vela.cpp: concatenating them in
// the order below reproduces that file byte for byte apart from
// this header comment, so behaviour cannot drift from the split. They are not yet
// separate translation units — most of the code uses internal
// linkage (static helpers, anonymous namespaces) and order-dependent
// declarations, so a multi-TU split needs a declaration pass first
// (see ROADMAP "Source layout").
//
// Build:  make            (or: g++ -std=c++17 -O3 -Wall -Wextra
//                          -pedantic -pthread -o vela vela.cpp)
// Run:    ./vela program.vel
// REPL:   ./vela

#include "src/common.hpp"
#include "src/lexer.hpp"
#include "src/values.hpp"
#include "src/ast.hpp"
#include "src/interp.hpp"
#include "src/tensor.hpp"
#include "src/eval.hpp"
#include "src/exec.hpp"
#include "src/ffi.hpp"
#include "src/interpreter.hpp"
#include "src/vm.hpp"
#include "src/art.hpp"
#include "src/regex.hpp"
#include "src/sha256.hpp"
#include "src/archive.hpp"
#include "src/parallel.hpp"
#include "src/builtins.hpp"
#include "src/parser.hpp"
#include "src/modules.hpp"
#include "src/cli.hpp"
#include "src/formatter.hpp"
#include "src/build.hpp"
#include "src/namecheck.hpp"
#include "src/lsp.hpp"
#include "src/contracts.hpp"
#include "src/main.hpp"
