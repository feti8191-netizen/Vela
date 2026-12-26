#pragma once
// ---------------------------------------------------------------------------
// Shared declarations for every translation unit.
//
// Source layout: the interpreter is built from separate translation
// units (src/*.cpp, one per logical module, plus vela.cpp for the
// entry point and CLI). This header is the one place they all meet:
//
//   * the core type modules (common, lexer, values, ast, interp) —
//     class definitions plus small helpers. Helpers defined there
//     are `inline` and shared globals are C++17 inline variables, so
//     every unit sees exactly one copy of the GC registry, the set
//     token, the annotation guards, g_programArgs and friends.
//   * extern declarations for the entry points each module exports
//     to the others (tensor/eval/exec/vm helpers, archive, sha,
//     contracts, formatter, name check, LSP). Everything not listed
//     here stays `static` inside its own module: internal linkage is
//     the default, exporting is deliberate.
//
// A module's .cpp includes this header, then its own src/<module>.hpp
// body. Leaf modules used by only one unit (art, regex, parallel —
// builtins only) are included by that unit directly and need no
// declarations here. Parser (src/parser.hpp) is a header-only class
// included by the units that parse: vela.cpp and src/lsp.cpp.
// ---------------------------------------------------------------------------

#include "common.hpp"
#include "lexer.hpp"
#include "values.hpp"
#include "ast.hpp"
#include "interp.hpp"

// Shared by the interpreter and VM units.
struct DepthGuard {
    int& d;
    explicit DepthGuard(int& d) : d(d) { ++d; }
    ~DepthGuard() { --d; }
};

// Set by main() / the standalone-app loader (src/modules.hpp,
// src/build.hpp); read by the import fallback and the LSP.
inline std::string g_exeDir;
inline std::map<std::string, std::string> g_embeddedFiles;
inline std::string g_embeddedMain;

// --- src/tensor.cpp ---------------------------------------------------------
std::string tensorShapeText(const std::vector<long long>& shape);
long long tensorNumel(const std::vector<long long>& shape);
std::vector<long long> tensorStrides(const std::vector<long long>& shape);
Value makeTensor(std::vector<long long> shape, std::vector<double> data,
                 const std::string& device = "cpu");
Value snapshotValue(const Value& root);
std::string tensorToString(const TensorData& t);
void requireDevice(const std::string& device, int line);
const TensorData& needTensor(const Value& v, const char* what, int line);
std::vector<long long> broadcastShape(const std::vector<long long>& a,
                                      const std::vector<long long>& b,
                                      const std::string& op, int line);
Value tensorBinary(const std::string& op, const Value& a, const Value& b, int line);
Value tensorUnary(const TensorData& t, int gpuCode,
                  const std::function<double(double)>& fn);
Value tensorMatmul(const Value& av, const Value& bv, int line);
long long normalizeAxis(long long axis, size_t ndim, const std::string& what, int line);
Value tensorReduce(const TensorData& t, long long axis, bool keepDim, bool mean, int line);
Value tensorFromValue(const Value& v, const std::string& device, int line);
Value tensorToList(const TensorData& t);
std::vector<long long> parseShapeArg(const Value& v, const std::string& what, int line);
Value applyBinary(const std::string& op, const Value& a, const Value& b, int line);
Value applyBinaryCode(int code, const std::string& op, const Value& a, const Value& b, int line);
Value indexGet(const Value& obj, const Value& idx, int line);
void indexSet(Value& obj, const Value& idx, const Value& val, int line);

// GPU status/entry points used by builtins (defined in src/tensor.cpp).
namespace vela_gpu {
struct Info {
    bool available = false;
    std::string backend = "cpu";
    std::string name;
    std::string vendor;
    bool fp64 = false;
    long long maxWorkGroup = 0;
    std::string reason;
};
Info& info();
bool tryInit();
bool transpose2d(const TensorData& a, std::vector<double>& out);
} // namespace vela_gpu

// --- src/eval.cpp -----------------------------------------------------------
void assignIndexTarget(IndexExpr* ie, const EnvPtr& env, Interpreter& I,
                       const Value& v, int line);
bool evalPlus(Interpreter& I, const Value& a, const Value& b, int line, Value& out);
Value applyUnary(const std::string& op, const Value& v, int line);
void syncModuleMap(Value& obj, Interpreter& I);
bool isInternalKey(const std::string& k);
bool isShapedMap(const Value& v);
Value indexGetModule(Interpreter& I, Value obj, const Value& idx, int line);
Value fieldGet(Interpreter& I, Value obj, const std::string& field,
               bool optional, int line);
bool validFormatSpec(const std::string& spec, std::string& err);
std::string formatWithSpec(const Value& v, const std::string& specText, int line);
// Pattern helpers the parser's match diagnostics share with eval.
bool patternIsCatchAll(const Pattern& p);
bool patternCoversVariant(const Pattern& p, const std::string& tag, size_t arity);
std::string describePattern(const Pattern& p);
std::string matchExhaustivenessError(const std::vector<MatchArm>& arms,
                                     const EnvPtr& env, const Value* subject,
                                     bool condStyle);

// --- src/exec.cpp -----------------------------------------------------------
bool evalContractClause(const ContractClause& clause, const EnvPtr& env,
                        Interpreter& I, std::string& problem);
void fieldSet(Interpreter& I, Value obj, const std::string& field,
              const Value& v, int line, const EnvPtr& env);
void checkDeclaration(const EnvPtr& env, const std::string& name,
                      const std::string& kind, int line);
[[noreturn]] void rethrowWithDefer(std::exception_ptr orig,
                                   std::exception_ptr deferError);

// --- src/vm.cpp -------------------------------------------------------------
bool vmCompileFunction(Interpreter& I, const std::shared_ptr<Function>& fn);
Value vmCallFast(Interpreter& I, const std::shared_ptr<Function>& fn,
                 std::vector<Value>& args, int line);
Value vmRunBody(Interpreter& I, const std::shared_ptr<Function>& fn,
                const std::vector<Value>& paramValues);
bool vmRunTopLevel(Interpreter& I, const std::vector<StmtPtr>& program);

// --- src/archive.cpp --------------------------------------------------------
namespace vela_archive {
struct ZipEntry {
    std::string name;
    uint16_t method = 0, flags = 0;
    uint32_t crc = 0, compSize = 0, size = 0, localAt = 0, extAttrs = 0;
    bool isDir() const { return !name.empty() && name.back() == '/'; }
};
inline const size_t kMaxTotal = (size_t)512 * 1024 * 1024;
bool safeName(const std::string& name, std::string& why);
std::string gzipMake(const std::string& data);
bool gzipRead(const std::string& data, size_t maxOut, std::string& out, std::string& err);
bool zipParse(const std::string& data, std::vector<ZipEntry>& entries, std::string& err);
bool zipEntryData(const std::string& data, const ZipEntry& e,
                  std::string& out, std::string& err);
std::string zipMake(const std::vector<std::pair<std::string, std::string>>& files);
} // namespace vela_archive

// --- src/sha256.cpp ---------------------------------------------------------
namespace vela_sha {
std::string digest(const std::string& data);
std::string hex(const std::string& raw);
std::string hmac(const std::string& key, const std::string& data);
} // namespace vela_sha

// --- src/contracts.cpp ------------------------------------------------------
namespace vela_contracts {
std::vector<std::pair<int, std::string>>
checkContracts(const std::vector<StmtPtr>& program);
} // namespace vela_contracts

// --- src/formatter.cpp / src/namecheck.cpp / src/lsp.cpp --------------------
std::string formatSource(const std::string& src);
std::string stripShebangLine(const std::string& src);
std::vector<std::pair<int, std::string>>
checkNames(const std::vector<StmtPtr>& program);
int runLsp();

// --- vela.cpp (CLI) ---------------------------------------------------------
std::string hintFor(const std::string& msg);
std::string readWholeFile(const std::string& path, bool& ok);
