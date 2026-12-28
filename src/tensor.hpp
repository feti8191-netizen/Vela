// ---------------------------------------------------------------------------
// Tensors + AI math (native core)
//
// Why native? Training a neural net is millions of multiply-adds.
// In interpreted Vela loops that is far too slow to be real; in one
// contiguous block of doubles with C++ loops it is fast on CPU, and
// the same flat block can be handed to a GPU. So the tensor value,
// broadcasting arithmetic, matmul, reductions and activations live
// here, while autograd / layers / optimizers / data live in readable
// Vela in std/ai.vel — the part a learner should be able to read.
//
// Devices are honest: "cpu" always works. "gpu" only works when a
// real OpenCL GPU device answered at runtime (loaded with dlopen,
// no headers and no link dependency, so the one-file build is
// unchanged). Asking for gpu without one is a clean error that says
// what happened and how to fix it — never a silent CPU fake.
// ---------------------------------------------------------------------------

std::string tensorShapeText(const std::vector<long long>& shape) {
    std::string out = "[";
    for (size_t i = 0; i < shape.size(); i++) {
        if (i) out += ", ";
        out += std::to_string(shape[i]);
    }
    return out + "]";
}

long long tensorNumel(const std::vector<long long>& shape) {
    long long n = 1;
    for (long long d : shape) n *= d;
    return shape.empty() ? 1 : n;
}

std::vector<long long> tensorStrides(const std::vector<long long>& shape) {
    std::vector<long long> st(shape.size(), 1);
    for (long long i = static_cast<long long>(shape.size()) - 2; i >= 0; i--)
        st[static_cast<size_t>(i)] = st[static_cast<size_t>(i) + 1] * shape[static_cast<size_t>(i) + 1];
    return st;
}

Value makeTensor(std::vector<long long> shape, std::vector<double> data,
                        const std::string& device) { // default "cpu" is in vela.hpp
    auto t = std::make_shared<TensorData>();
    t->shape = std::move(shape);
    t->data = std::move(data);
    t->device = device;
    return Value::Tensor(t);
}

Value snapshotValue(const Value& root) {
    if (root.kind != Value::Kind::Arr && root.kind != Value::Kind::Map &&
        root.kind != Value::Kind::Tensor)
        return root; // scalars, strings, ranges, functions: already values
    // First pass: an empty copy of every container, memoised by
    // identity so shared parts stay shared and cycles stay cycles.
    // Second pass: fill the copies. No recursion, so a value nested
    // 100000 deep snapshots without touching the C++ stack.
    std::unordered_map<const void*, Value> memo;
    std::vector<Value> work;
    auto emptyCopy = [&](const Value& v) -> Value {
        const void* id = v.kind == Value::Kind::Arr ? (const void*)v.arr.get()
                       : v.kind == Value::Kind::Map ? (const void*)v.map.get()
                                                    : (const void*)v.tensor.get();
        auto it = memo.find(id);
        if (it != memo.end()) return it->second;
        Value copy;
        if (v.kind == Value::Kind::Arr)
            copy = Value::Arr(gcMake<std::vector<Value>>(GcKind::Arr));
        else if (v.kind == Value::Kind::Map)
            copy = Value::Map(gcMake<std::map<std::string, Value>>(GcKind::Map));
        else
            copy = makeTensor(v.tensor->shape, v.tensor->data, v.tensor->device);
        memo.emplace(id, copy);
        work.push_back(v);
        return copy;
    };
    Value out = emptyCopy(root);
    while (!work.empty()) {
        Value v = work.back();
        work.pop_back();
        if (v.kind == Value::Kind::Tensor) continue; // data copied above
        Value copy = emptyCopy(v);
        auto child = [&](const Value& c) -> Value {
            if (c.kind == Value::Kind::Arr || c.kind == Value::Kind::Map ||
                c.kind == Value::Kind::Tensor)
                return emptyCopy(c);
            return c;
        };
        if (v.kind == Value::Kind::Arr) {
            copy.arr->reserve(v.arr->size());
            for (const auto& c : *v.arr) copy.arr->push_back(child(c));
        } else {
            for (const auto& kv : *v.map) (*copy.map)[kv.first] = child(kv.second);
        }
    }
    return out;
}

std::string tensorToString(const TensorData& t) {
    long long total = tensorNumel(t.shape);
    if (total > 64 || t.shape.size() > 3) {
        return "tensor(shape=" + tensorShapeText(t.shape) +
               ", device=\"" + t.device + "\")";
    }
    std::function<std::string(size_t, long long)> render =
        [&](size_t dim, long long offset) -> std::string {
        if (dim == t.shape.size()) return numToString(t.data[static_cast<size_t>(offset)]);
        long long stride = 1;
        for (size_t i = dim + 1; i < t.shape.size(); i++) stride *= t.shape[i];
        std::string out = "[";
        for (long long i = 0; i < t.shape[dim]; i++) {
            if (i) out += ", ";
            out += render(dim + 1, offset + i * stride);
        }
        return out + "]";
    };
    std::string body = t.shape.empty() ? numToString(t.data.empty() ? 0 : t.data[0])
                                       : render(0, 0);
    if (t.device != "cpu") return "tensor(" + body + ", device=\"" + t.device + "\")";
    return "tensor(" + body + ")";
}

// --- OpenCL GPU backend (dlopen, zero build dependencies) -----------------
namespace vela_gpu {

// Info is declared in vela.hpp (builtins reports GPU status).

#if defined(VELA_NO_GPU) || defined(_WIN32)
// Windows-native Vela does not build yet (POSIX only, ROADMAP item 11),
// so there is no LoadLibrary path to test; say so plainly.
Info& info() {
    static Info i;
    i.reason = "this Vela was built without the GPU backend (VELA_NO_GPU) or for a platform without one yet";
    return i;
}
bool tryInit() { return false; }
inline bool binary(const std::string&, const TensorData&, const TensorData&,
                   const std::vector<long long>&, std::vector<double>&) { return false; }
inline bool unary(int, const TensorData&, std::vector<double>&) { return false; }
inline bool matmul(const TensorData&, const TensorData&, long long, long long, long long,
                   std::vector<double>&) { return false; }
bool transpose2d(const TensorData&, std::vector<double>&) { return false; }
inline bool reduceSum(const TensorData&, long long, const std::vector<long long>&,
                      std::vector<double>&) { return false; }

#else
using cl_int = int32_t;
using cl_uint = uint32_t;
using cl_ulong = uint64_t;
using cl_bool = uint32_t;
using Handle = void*;
struct Int4 { int32_t x, y, z, w; };

struct Api {
    void* lib = nullptr;
    cl_int (*getPlatformIDs)(cl_uint, Handle*, cl_uint*) = nullptr;
    cl_int (*getDeviceIDs)(Handle, cl_ulong, cl_uint, Handle*, cl_uint*) = nullptr;
    cl_int (*getDeviceInfo)(Handle, cl_uint, size_t, void*, size_t*) = nullptr;
    Handle (*createContext)(const void*, cl_uint, const Handle*, void*, void*, cl_int*) = nullptr;
    Handle (*createQueue)(Handle, Handle, cl_ulong, cl_int*) = nullptr;
    Handle (*createProgram)(Handle, cl_uint, const char**, const size_t*, cl_int*) = nullptr;
    cl_int (*buildProgram)(Handle, cl_uint, const Handle*, const char*, void*, void*) = nullptr;
    cl_int (*getProgramBuildInfo)(Handle, Handle, cl_uint, size_t, void*, size_t*) = nullptr;
    Handle (*createKernel)(Handle, const char*, cl_int*) = nullptr;
    cl_int (*setKernelArg)(Handle, cl_uint, size_t, const void*) = nullptr;
    Handle (*createBuffer)(Handle, cl_ulong, size_t, void*, cl_int*) = nullptr;
    cl_int (*enqueueWrite)(Handle, Handle, cl_bool, size_t, size_t, const void*, cl_uint, const Handle*, Handle*) = nullptr;
    cl_int (*enqueueRead)(Handle, Handle, cl_bool, size_t, size_t, void*, cl_uint, const Handle*, Handle*) = nullptr;
    cl_int (*enqueueNDRange)(Handle, Handle, cl_uint, const size_t*, const size_t*, const size_t*, cl_uint, const Handle*, Handle*) = nullptr;
    cl_int (*finish)(Handle) = nullptr;
    cl_int (*releaseMem)(Handle) = nullptr;
    cl_int (*releaseKernel)(Handle) = nullptr;
};

struct Runtime {
    Api api;
    Info info;
    bool tried = false;
    Handle device = nullptr, context = nullptr, queue = nullptr, program = nullptr;
};

inline Runtime& rt() { static Runtime r; return r; }
Info& info() { return rt().info; }

inline const char* kernelSource(bool fp64) {
    static const std::string src64 =
        "#pragma OPENCL EXTENSION cl_khr_fp64 : enable\n"
        "typedef double real;\n";
    static const std::string src32 = "typedef float real;\n";
    static const char* body = R"CL(
__kernel void vela_binary(__global const real* a, __global const real* b,
                          __global real* out, int4 oshape, int4 astride,
                          int4 bstride, int op, int n) {
    int gid = get_global_id(0);
    if (gid >= n) return;
    int tmp = gid;
    int ia = 0, ib = 0;
    int os[4] = {oshape.x, oshape.y, oshape.z, oshape.w};
    int as[4] = {astride.x, astride.y, astride.z, astride.w};
    int bs[4] = {bstride.x, bstride.y, bstride.z, bstride.w};
    int coord[4];
    for (int d = 3; d >= 0; d--) { coord[d] = tmp % os[d]; tmp /= os[d]; }
    for (int d = 0; d < 4; d++) { ia += coord[d] * as[d]; ib += coord[d] * bs[d]; }
    real x = a[ia], y = b[ib], r = 0;
    if (op == 0) r = x + y;
    else if (op == 1) r = x - y;
    else if (op == 2) r = x * y;
    else if (op == 3) r = x / y;
    else if (op == 4) r = fmod(x, y);
    else r = pow(x, y);
    out[gid] = r;
}
__kernel void vela_unary(__global const real* a, __global real* out,
                         int op, int n) {
    int gid = get_global_id(0);
    if (gid >= n) return;
    real x = a[gid], r = 0;
    if (op == 0) r = -x;
    else if (op == 1) r = x > 0 ? x : 0;
    else if (op == 2) r = 1 / (1 + exp(-x));
    else if (op == 3) r = tanh(x);
    else if (op == 4) r = exp(x);
    else if (op == 5) r = log(x);
    else if (op == 6) r = sqrt(x);
    else if (op == 7) r = fabs(x);
    else if (op == 8) r = floor(x);
    else if (op == 9) r = ceil(x);
    else if (op == 10) r = round(x);
    else r = (real)((x > 0) - (x < 0));
    out[gid] = r;
}
__kernel void vela_matmul(__global const real* a, __global const real* b,
                          __global real* out, int M, int N, int K) {
    int gid = get_global_id(0);
    if (gid >= M * N) return;
    int row = gid / N, col = gid % N;
    real acc = 0;
    for (int k = 0; k < K; k++) acc += a[row * K + k] * b[k * N + col];
    out[gid] = acc;
}
__kernel void vela_transpose(__global const real* a, __global real* out,
                             int rows, int cols) {
    int gid = get_global_id(0);
    if (gid >= rows * cols) return;
    int r = gid / cols, c = gid % cols;
    out[c * rows + r] = a[gid];
}
__kernel void vela_reduce_sum(__global const real* a, __global real* out,
                              int4 oshape, int4 istride, int axis,
                              int axisDim, int n) {
    int gid = get_global_id(0);
    if (gid >= n) return;
    int tmp = gid;
    int os[4] = {oshape.x, oshape.y, oshape.z, oshape.w};
    int is[4] = {istride.x, istride.y, istride.z, istride.w};
    int coord[4];
    for (int d = 3; d >= 0; d--) { coord[d] = tmp % os[d]; tmp /= os[d]; }
    int base = 0;
    for (int d = 0; d < 4; d++) if (d != axis) base += coord[d] * is[d];
    real acc = 0;
    for (int i = 0; i < axisDim; i++) acc += a[base + i * is[axis]];
    out[gid] = acc;
}
)CL";
    static std::string full64, full32;
    if (full64.empty()) { full64 = src64 + body; full32 = src32 + body; }
    return fp64 ? full64.c_str() : full32.c_str();
}

inline bool loadApi(std::string& reason) {
    Runtime& r = rt();
    const char* names[] = {"libOpenCL.so.1", "libOpenCL.so",
                           "/System/Library/Frameworks/OpenCL.framework/OpenCL"};
    for (const char* n : names) {
        r.api.lib = dlopen(n, RTLD_NOW);
        if (r.api.lib) break;
    }
    if (!r.api.lib) {
        reason = "the OpenCL library (libOpenCL) was not found on this machine";
        return false;
    }
    auto sym = [&](const char* name) -> void* { return dlsym(r.api.lib, name); };
    r.api.getPlatformIDs = reinterpret_cast<decltype(r.api.getPlatformIDs)>(sym("clGetPlatformIDs"));
    r.api.getDeviceIDs = reinterpret_cast<decltype(r.api.getDeviceIDs)>(sym("clGetDeviceIDs"));
    r.api.getDeviceInfo = reinterpret_cast<decltype(r.api.getDeviceInfo)>(sym("clGetDeviceInfo"));
    r.api.createContext = reinterpret_cast<decltype(r.api.createContext)>(sym("clCreateContext"));
    r.api.createQueue = reinterpret_cast<decltype(r.api.createQueue)>(sym("clCreateCommandQueue"));
    r.api.createProgram = reinterpret_cast<decltype(r.api.createProgram)>(sym("clCreateProgramWithSource"));
    r.api.buildProgram = reinterpret_cast<decltype(r.api.buildProgram)>(sym("clBuildProgram"));
    r.api.getProgramBuildInfo = reinterpret_cast<decltype(r.api.getProgramBuildInfo)>(sym("clGetProgramBuildInfo"));
    r.api.createKernel = reinterpret_cast<decltype(r.api.createKernel)>(sym("clCreateKernel"));
    r.api.setKernelArg = reinterpret_cast<decltype(r.api.setKernelArg)>(sym("clSetKernelArg"));
    r.api.createBuffer = reinterpret_cast<decltype(r.api.createBuffer)>(sym("clCreateBuffer"));
    r.api.enqueueWrite = reinterpret_cast<decltype(r.api.enqueueWrite)>(sym("clEnqueueWriteBuffer"));
    r.api.enqueueRead = reinterpret_cast<decltype(r.api.enqueueRead)>(sym("clEnqueueReadBuffer"));
    r.api.enqueueNDRange = reinterpret_cast<decltype(r.api.enqueueNDRange)>(sym("clEnqueueNDRangeKernel"));
    r.api.finish = reinterpret_cast<decltype(r.api.finish)>(sym("clFinish"));
    r.api.releaseMem = reinterpret_cast<decltype(r.api.releaseMem)>(sym("clReleaseMemObject"));
    r.api.releaseKernel = reinterpret_cast<decltype(r.api.releaseKernel)>(sym("clReleaseKernel"));
    if (!r.api.getPlatformIDs || !r.api.getDeviceIDs || !r.api.createContext ||
        !r.api.createQueue || !r.api.createProgram || !r.api.buildProgram ||
        !r.api.createKernel || !r.api.setKernelArg || !r.api.createBuffer ||
        !r.api.enqueueWrite || !r.api.enqueueRead || !r.api.enqueueNDRange) {
        reason = "the OpenCL library is missing functions Vela needs";
        return false;
    }
    return true;
}

inline std::string deviceString(Handle dev, cl_uint what) {
    char buf[1024] = {0};
    size_t got = 0;
    if (rt().api.getDeviceInfo(dev, what, sizeof(buf) - 1, buf, &got) != 0) return "";
    return std::string(buf);
}

bool tryInit() {
    Runtime& r = rt();
    if (r.tried) return r.info.available;
    r.tried = true;
    std::string reason;
    if (!loadApi(reason)) { r.info.reason = reason; return false; }
    cl_uint nPlat = 0;
    if (r.api.getPlatformIDs(0, nullptr, &nPlat) != 0 || nPlat == 0) {
        r.info.reason = "no OpenCL platforms were found (no GPU driver answered)";
        return false;
    }
    std::vector<Handle> plats(nPlat);
    r.api.getPlatformIDs(nPlat, plats.data(), nullptr);
    const cl_ulong CL_DEVICE_TYPE_GPU = 1ull << 2;
    const cl_ulong CL_DEVICE_TYPE_CPU = 1ull << 1;
    // CI/pocl proof path: CPU OpenCL devices only with explicit opt-in,
    // labelled honestly below, never presented as a GPU.
    const char* allowCpu = std::getenv("VELA_GPU_ALLOW_CPU");
    bool cpuOptIn = allowCpu && std::string(allowCpu) == "1";
    Handle dev = nullptr;
    bool devIsCpu = false;
    for (int pass = 0; pass < 2 && !dev; pass++) {
        cl_ulong want = pass == 0 ? CL_DEVICE_TYPE_GPU : CL_DEVICE_TYPE_CPU;
        if (pass == 1 && !cpuOptIn) break;
        for (Handle p : plats) {
            cl_uint nDev = 0;
            if (r.api.getDeviceIDs(p, want, 0, nullptr, &nDev) == 0 && nDev > 0) {
                std::vector<Handle> devs(nDev);
                r.api.getDeviceIDs(p, want, nDev, devs.data(), nullptr);
                dev = devs[0];
                devIsCpu = pass == 1;
                break;
            }
        }
    }
    if (!dev) {
        r.info.reason = cpuOptIn
            ? "OpenCL is present but no GPU or CPU device was found"
            : "OpenCL is present but no GPU device was found (set VELA_GPU_ALLOW_CPU=1 to allow a CPU OpenCL device such as pocl for testing)";
        return false;
    }
    if (devIsCpu) r.info.backend = "opencl-cpu";
    r.device = dev;
    r.info.name = deviceString(dev, 0x102B);    // CL_DEVICE_NAME
    r.info.vendor = deviceString(dev, 0x102C);  // CL_DEVICE_VENDOR
    std::string ext = deviceString(dev, 0x1030); // CL_DEVICE_EXTENSIONS
    r.info.fp64 = ext.find("cl_khr_fp64") != std::string::npos;
    size_t wg = 0;
    if (r.api.getDeviceInfo(dev, 0x1004, sizeof(wg), &wg, nullptr) == 0)
        r.info.maxWorkGroup = static_cast<long long>(wg);
    cl_int err = 0;
    r.context = r.api.createContext(nullptr, 1, &dev, nullptr, nullptr, &err);
    if (!r.context) { r.info.reason = "could not create an OpenCL context"; return false; }
    r.queue = r.api.createQueue(r.context, dev, 0, &err);
    if (!r.queue) { r.info.reason = "could not create an OpenCL command queue"; return false; }
    const char* src = kernelSource(r.info.fp64);
    r.program = r.api.createProgram(r.context, 1, &src, nullptr, &err);
    if (!r.program) { r.info.reason = "could not create the OpenCL kernel program"; return false; }
    if (r.api.buildProgram(r.program, 1, &dev, nullptr, nullptr, nullptr) != 0) {
        char log[2048] = {0};
        if (r.api.getProgramBuildInfo)
            r.api.getProgramBuildInfo(r.program, dev, 0x1183, sizeof(log) - 1, log, nullptr);
        r.info.reason = std::string("the GPU kernels did not compile on this device: ") + log;
        return false;
    }
    r.info.available = true;
    if (!devIsCpu) r.info.backend = "opencl";
    r.info.reason = "";
    return true;
}

// Run one kernel: inputs are host double blocks, output is one host
// double block. Conversion to float happens only when the device has
// no fp64, and gpu_info() reports that honestly.
struct GpuRun {
    std::vector<Handle> bufs;
    Handle kernel = nullptr;
    ~GpuRun() {
        Runtime& r = rt();
        for (Handle b : bufs) if (b && r.api.releaseMem) r.api.releaseMem(b);
        if (kernel && r.api.releaseKernel) r.api.releaseKernel(kernel);
    }
    Handle upload(const std::vector<double>& data) {
        Runtime& r = rt();
        cl_int err = 0;
        size_t bytes = (r.info.fp64 ? sizeof(double) : sizeof(float)) *
                       (data.empty() ? 1 : data.size());
        Handle buf = r.api.createBuffer(r.context, 1 /*READ_WRITE*/, bytes, nullptr, &err);
        if (!buf) throw RuntimeError(0, "GPU buffer allocation failed");
        bufs.push_back(buf);
        if (!data.empty()) {
            if (r.info.fp64) {
                if (r.api.enqueueWrite(r.queue, buf, 1, 0, bytes, data.data(), 0, nullptr, nullptr) != 0)
                    throw RuntimeError(0, "GPU upload failed");
            } else {
                std::vector<float> f(data.begin(), data.end());
                if (r.api.enqueueWrite(r.queue, buf, 1, 0, bytes, f.data(), 0, nullptr, nullptr) != 0)
                    throw RuntimeError(0, "GPU upload failed");
            }
        }
        return buf;
    }
    Handle output(size_t n) {
        Runtime& r = rt();
        cl_int err = 0;
        size_t bytes = (r.info.fp64 ? sizeof(double) : sizeof(float)) * (n ? n : 1);
        Handle buf = r.api.createBuffer(r.context, 1, bytes, nullptr, &err);
        if (!buf) throw RuntimeError(0, "GPU buffer allocation failed");
        bufs.push_back(buf);
        return buf;
    }
    void arg(cl_uint i, size_t size, const void* p) {
        if (rt().api.setKernelArg(kernel, i, size, p) != 0)
            throw RuntimeError(0, "GPU kernel argument failed");
    }
    void launch(const char* name) {
        Runtime& r = rt();
        cl_int err = 0;
        kernel = r.api.createKernel(r.program, name, &err);
        if (!kernel) throw RuntimeError(0, std::string("GPU kernel '") + name + "' not found");
    }
    void run(size_t n, Handle outBuf, std::vector<double>& out) {
        Runtime& r = rt();
        size_t global = n ? n : 1;
        if (r.api.enqueueNDRange(r.queue, kernel, 1, nullptr, &global, nullptr, 0, nullptr, nullptr) != 0)
            throw RuntimeError(0, "GPU kernel launch failed");
        if (r.api.finish) r.api.finish(r.queue);
        out.assign(n, 0.0);
        if (n == 0) return;
        if (r.info.fp64) {
            if (r.api.enqueueRead(r.queue, outBuf, 1, 0, n * sizeof(double), out.data(), 0, nullptr, nullptr) != 0)
                throw RuntimeError(0, "GPU download failed");
        } else {
            std::vector<float> f(n);
            if (r.api.enqueueRead(r.queue, outBuf, 1, 0, n * sizeof(float), f.data(), 0, nullptr, nullptr) != 0)
                throw RuntimeError(0, "GPU download failed");
            for (size_t i = 0; i < n; i++) out[i] = f[i];
        }
    }
};

inline Int4 pad4(const std::vector<long long>& v, long long fill) {
    Int4 r{static_cast<int32_t>(fill), static_cast<int32_t>(fill),
           static_cast<int32_t>(fill), static_cast<int32_t>(fill)};
    int32_t* slots[4] = {&r.x, &r.y, &r.z, &r.w};
    size_t off = 4 - std::min<size_t>(v.size(), 4);
    for (size_t i = 0; i < v.size() && i < 4; i++)
        *slots[off + i] = static_cast<int32_t>(v[i]);
    return r;
}

inline bool binary(const std::string& op, const TensorData& a, const TensorData& b,
                   const std::vector<long long>& oshape, std::vector<double>& out) {
    if (!tryInit() || oshape.size() > 4) return false;
    auto bstrides = [](const std::vector<long long>& s, size_t nd) {
        std::vector<long long> st(nd, 0);
        auto real = tensorStrides(s);
        size_t off = nd - s.size();
        for (size_t i = 0; i < s.size(); i++)
            st[off + i] = (s[i] == 1) ? 0 : real[i];
        return st;
    };
    size_t nd = oshape.size();
    Int4 os = pad4(oshape, 1);
    Int4 as = pad4(bstrides(a.shape, nd), 0);
    Int4 bs = pad4(bstrides(b.shape, nd), 0);
    int code = op == "+" ? 0 : op == "-" ? 1 : op == "*" ? 2 : op == "/" ? 3 : op == "%" ? 4 : 5;
    int n = static_cast<int>(tensorNumel(oshape));
    GpuRun g;
    Handle ba = g.upload(a.data), bb = g.upload(b.data);
    Handle bo = g.output(static_cast<size_t>(n));
    g.launch("vela_binary");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bb);
    g.arg(2, sizeof(Handle), &bo); g.arg(3, sizeof(Int4), &os);
    g.arg(4, sizeof(Int4), &as);   g.arg(5, sizeof(Int4), &bs);
    g.arg(6, sizeof(int), &code);  g.arg(7, sizeof(int), &n);
    g.run(static_cast<size_t>(n), bo, out);
    return true;
}

inline bool unary(int code, const TensorData& a, std::vector<double>& out) {
    if (!tryInit()) return false;
    int n = static_cast<int>(a.data.size());
    GpuRun g;
    Handle ba = g.upload(a.data);
    Handle bo = g.output(a.data.size());
    g.launch("vela_unary");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bo);
    g.arg(2, sizeof(int), &code);  g.arg(3, sizeof(int), &n);
    g.run(a.data.size(), bo, out);
    return true;
}

inline bool matmul(const TensorData& a, const TensorData& b,
                   long long M, long long N, long long K, std::vector<double>& out) {
    if (!tryInit()) return false;
    int m = static_cast<int>(M), n = static_cast<int>(N), k = static_cast<int>(K);
    GpuRun g;
    Handle ba = g.upload(a.data), bb = g.upload(b.data);
    Handle bo = g.output(static_cast<size_t>(M * N));
    g.launch("vela_matmul");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bb);
    g.arg(2, sizeof(Handle), &bo); g.arg(3, sizeof(int), &m);
    g.arg(4, sizeof(int), &n);     g.arg(5, sizeof(int), &k);
    g.run(static_cast<size_t>(M * N), bo, out);
    return true;
}

bool transpose2d(const TensorData& a, std::vector<double>& out) {
    if (!tryInit() || a.shape.size() != 2) return false;
    int rows = static_cast<int>(a.shape[0]), cols = static_cast<int>(a.shape[1]);
    GpuRun g;
    Handle ba = g.upload(a.data);
    Handle bo = g.output(a.data.size());
    g.launch("vela_transpose");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bo);
    g.arg(2, sizeof(int), &rows);  g.arg(3, sizeof(int), &cols);
    g.run(a.data.size(), bo, out);
    return true;
}

inline bool reduceSum(const TensorData& a, long long axis,
                      const std::vector<long long>& oshape, std::vector<double>& out) {
    if (!tryInit() || a.shape.size() > 4) return false;
    Int4 os = pad4(oshape, 1);
    Int4 is = pad4(tensorStrides(a.shape), 0);
    int ax = static_cast<int>(axis + (4 - static_cast<long long>(a.shape.size())));
    int axisDim = static_cast<int>(a.shape[static_cast<size_t>(axis)]);
    int n = static_cast<int>(tensorNumel(oshape));
    GpuRun g;
    Handle ba = g.upload(a.data);
    Handle bo = g.output(static_cast<size_t>(n));
    g.launch("vela_reduce_sum");
    g.arg(0, sizeof(Handle), &ba); g.arg(1, sizeof(Handle), &bo);
    g.arg(2, sizeof(Int4), &os);   g.arg(3, sizeof(Int4), &is);
    g.arg(4, sizeof(int), &ax);    g.arg(5, sizeof(int), &axisDim);
    g.arg(6, sizeof(int), &n);
    g.run(static_cast<size_t>(n), bo, out);
    return true;
}
#endif
} // namespace vela_gpu

void requireDevice(const std::string& device, int line) {
    if (device == "cpu") return;
    if (device == "gpu") {
        if (vela_gpu::tryInit()) return;
        throw RuntimeError(line,
            "GPU training was asked for, but no GPU backend answered: " +
            vela_gpu::info().reason +
            ". How to fix: use device \"cpu\" (it always works), or run on a machine "
            "whose GPU driver provides OpenCL (for example the AMD driver on Windows, "
            "or a Linux OpenCL ICD) and check gpu_info() — Vela will not pretend the "
            "CPU is a GPU");
    }
    throw RuntimeError(line, "unknown device \"" + device +
                             "\" — devices are \"cpu\" and \"gpu\"");
}

const TensorData& needTensor(const Value& v, const char* what, int line) {
    if (v.kind != Value::Kind::Tensor)
        throw RuntimeError(line, std::string(what) + " expects a tensor, got " + typeName(v) +
                                     " — make one with tensor([...])");
    return *v.tensor;
}

std::vector<long long> broadcastShape(const std::vector<long long>& a,
                                             const std::vector<long long>& b,
                                             const std::string& op, int line) {
    size_t nd = std::max(a.size(), b.size());
    std::vector<long long> out(nd, 1);
    for (size_t i = 0; i < nd; i++) {
        long long da = i + a.size() >= nd ? a[i + a.size() - nd] : 1;
        long long db = i + b.size() >= nd ? b[i + b.size() - nd] : 1;
        if (da == 0 || db == 0) {
            // A zero dimension broadcasts only with 0 or 1 and the
            // result stays empty (NumPy rule). Taking max(0, 1) = 1
            // here made tensor([]) + 1 read past the empty data.
            if (da == 0 && (db == 0 || db == 1)) out[i] = 0;
            else if (db == 0 && da == 1) out[i] = 0;
            else
                throw RuntimeError(line,
                    "tensor shapes " + tensorShapeText(a) + " and " + tensorShapeText(b) +
                    " cannot broadcast for '" + op + "' — dimensions must match or be 1");
        }
        else if (da == db || da == 1 || db == 1) out[i] = std::max(da, db);
        else
            throw RuntimeError(line,
                "tensor shapes " + tensorShapeText(a) + " and " + tensorShapeText(b) +
                " cannot broadcast for '" + op + "' — dimensions must match or be 1 "
                "(example: [32, 10] + [10] works, [32, 10] + [32] does not; "
                "reshape the second to [32, 1])");
    }
    return out;
}

static double applyScalarOp(const std::string& op, double x, double y) {
    if (op == "+") return x + y;
    if (op == "-") return x - y;
    if (op == "*") return x * y;
    if (op == "/") return x / y;   // tensor math follows float rules: x/0 is inf
    if (op == "%") return std::fmod(x, y);
    return std::pow(x, y);         // **
}

Value tensorBinary(const std::string& op, const Value& a, const Value& b, int line) {
    // One side may be a plain number (scalar broadcast).
    TensorData scalarA, scalarB;
    const TensorData* ta = nullptr;
    const TensorData* tb = nullptr;
    if (a.kind == Value::Kind::Tensor) ta = a.tensor.get();
    else if (a.kind == Value::Kind::Num) { scalarA.data = {a.n}; ta = &scalarA; }
    if (b.kind == Value::Kind::Tensor) tb = b.tensor.get();
    else if (b.kind == Value::Kind::Num) { scalarB.data = {b.n}; tb = &scalarB; }
    if (!ta || !tb)
        throw TypeMismatchError(line, "operator '" + op + "' with a tensor expects a tensor "
                                     "or a number on the other side (got " +
                                     typeName(a) + " and " + typeName(b) + ")");
    std::string device = "cpu";
    bool aGpu = ta->device == "gpu", bGpu = tb->device == "gpu";
    if (aGpu && bGpu) device = "gpu";
    else if (aGpu || bGpu) {
        const TensorData& other = aGpu ? *tb : *ta;
        bool otherScalar = other.shape.empty();
        if (!otherScalar)
            throw RuntimeError(line,
                "tensor device mismatch for '" + op + "': one tensor is on \"gpu\" and "
                "the other is on \"cpu\" — move one with to_device(t, \"gpu\") or "
                "to_device(t, \"cpu\") so both live in the same place");
        device = "gpu";
    }
    auto oshape = broadcastShape(ta->shape, tb->shape, op, line);
    long long total = tensorNumel(oshape);
    std::vector<double> out(static_cast<size_t>(total));
    if (device == "gpu" &&
        vela_gpu::binary(op, *ta, *tb, oshape, out))
        return makeTensor(oshape, std::move(out), device);
    if (device == "gpu")
        throw RuntimeError(line, "GPU tensor operation '" + op +
                                     "' could not run on the GPU backend");
    // Contiguous fast paths: same shape, or scalar broadcast. The
    // general path below recomputes coordinates per element.
    if (ta->shape == tb->shape || ta->shape.empty() || tb->shape.empty()) {
        const double* __restrict__ pa = ta->data.data();
        const double* __restrict__ pb = tb->data.data();
        double* __restrict__ po = out.data();
        bool aScalar = ta->shape.empty(), bScalar = tb->shape.empty();
        auto run = [&](auto fn) {
            if (aScalar) { double x = pa[0]; for (long long i = 0; i < total; i++) po[i] = fn(x, pb[i]); }
            else if (bScalar) { double y = pb[0]; for (long long i = 0; i < total; i++) po[i] = fn(pa[i], y); }
            else for (long long i = 0; i < total; i++) po[i] = fn(pa[i], pb[i]);
        };
        if (op == "+") run([](double x, double y) { return x + y; });
        else if (op == "-") run([](double x, double y) { return x - y; });
        else if (op == "*") run([](double x, double y) { return x * y; });
        else if (op == "/") run([](double x, double y) { return x / y; });
        else if (op == "%") run([](double x, double y) { return std::fmod(x, y); });
        else if (op == "**") run([](double x, double y) { return std::pow(x, y); });
        else goto general_path;
        return makeTensor(oshape, std::move(out), device);
    }
    general_path:
    auto stridesFor = [&](const std::vector<long long>& s) {
        std::vector<long long> st(oshape.size(), 0);
        auto real = tensorStrides(s);
        size_t off = oshape.size() - s.size();
        for (size_t i = 0; i < s.size(); i++)
            st[off + i] = (s[i] == 1) ? 0 : real[i];
        return st;
    };
    auto sa = stridesFor(ta->shape), sb = stridesFor(tb->shape);
    std::vector<long long> coord(oshape.size(), 0);
    for (long long flat = 0; flat < total; flat++) {
        long long tmp = flat, ia = 0, ib = 0;
        for (long long d = static_cast<long long>(oshape.size()) - 1; d >= 0; d--) {
            coord[static_cast<size_t>(d)] = oshape[static_cast<size_t>(d)] == 0
                ? 0 : tmp % oshape[static_cast<size_t>(d)];
            if (oshape[static_cast<size_t>(d)] != 0) tmp /= oshape[static_cast<size_t>(d)];
        }
        for (size_t d = 0; d < oshape.size(); d++) {
            ia += coord[d] * sa[d];
            ib += coord[d] * sb[d];
        }
        out[static_cast<size_t>(flat)] = applyScalarOp(
            op, ta->data[static_cast<size_t>(ia)], tb->data[static_cast<size_t>(ib)]);
    }
    return makeTensor(oshape, std::move(out), device);
}

Value tensorUnary(const TensorData& t, int gpuCode,
                         const std::function<double(double)>& fn) {
    std::vector<double> out(t.data.size());
    if (t.device == "gpu") {
        if (!vela_gpu::unary(gpuCode, t, out))
            throw RuntimeError(0, "GPU tensor operation could not run on the GPU backend");
        return makeTensor(t.shape, std::move(out), t.device);
    }
    for (size_t i = 0; i < t.data.size(); i++) out[i] = fn(t.data[i]);
    return makeTensor(t.shape, std::move(out), t.device);
}

Value tensorMatmul(const Value& av, const Value& bv, int line) {
    const TensorData& a = needTensor(av, "matmul", line);
    const TensorData& b = needTensor(bv, "matmul", line);
    if (a.device != b.device)
        throw RuntimeError(line,
            "matmul device mismatch: left tensor is on \"" + a.device +
            "\" and right tensor is on \"" + b.device +
            "\" — move one with to_device(...) so both live in the same place");
    if (a.shape.empty() || b.shape.empty())
        throw RuntimeError(line, "matmul needs at least 1-D tensors, got shapes " +
                                     tensorShapeText(a.shape) + " and " +
                                     tensorShapeText(b.shape));
    bool aVec = a.shape.size() == 1, bVec = b.shape.size() == 1;
    std::vector<long long> as = aVec ? std::vector<long long>{1, a.shape[0]} : a.shape;
    std::vector<long long> bs = bVec ? std::vector<long long>{b.shape[0], 1} : b.shape;
    long long M = as[as.size() - 2], K = as[as.size() - 1];
    long long K2 = bs[bs.size() - 2], N = bs[bs.size() - 1];
    if (K != K2)
        throw RuntimeError(line,
            "matmul shape mismatch: " + tensorShapeText(a.shape) + " @ " +
            tensorShapeText(b.shape) + " — the inner dimensions must match (" +
            std::to_string(K) + " vs " + std::to_string(K2) +
            "). How to fix: transpose one side, for example a @ transpose(b)");
    std::vector<long long> abatch(as.begin(), as.end() - 2);
    std::vector<long long> bbatch(bs.begin(), bs.end() - 2);
    auto batch = broadcastShape(abatch, bbatch, "@", line);
    std::vector<long long> oshape = batch;
    oshape.push_back(M); oshape.push_back(N);
    long long batches = tensorNumel(batch);
    std::vector<double> out(static_cast<size_t>(batches * M * N), 0.0);
    auto batchOffset = [&](const std::vector<long long>& s, long long batchIdx,
                           long long block) {
        // Offset of this batch block inside a possibly-broadcast tensor.
        std::vector<long long> coord(batch.size(), 0);
        long long tmp = batchIdx;
        for (long long d = static_cast<long long>(batch.size()) - 1; d >= 0; d--) {
            coord[static_cast<size_t>(d)] = batch[static_cast<size_t>(d)] == 0
                ? 0 : tmp % batch[static_cast<size_t>(d)];
            if (batch[static_cast<size_t>(d)] != 0) tmp /= batch[static_cast<size_t>(d)];
        }
        long long off = 0, stride = block;
        for (long long d = static_cast<long long>(s.size()) - 1; d >= 0; d--) {
            size_t bd = batch.size() - s.size() + static_cast<size_t>(d);
            long long c = (s[static_cast<size_t>(d)] == 1) ? 0 : coord[bd];
            off += c * stride;
            stride *= s[static_cast<size_t>(d)];
        }
        return off;
    };
    if (a.device == "gpu") {
        if (batches != 1)
            throw RuntimeError(line, "batched matmul on GPU is not supported yet — "
                                         "loop over batches, or move the tensors to \"cpu\"");
        if (!vela_gpu::matmul(a, b, M, N, K, out))
            throw RuntimeError(line, "GPU matmul could not run on the GPU backend");
    } else {
        for (long long batchIdx = 0; batchIdx < batches; batchIdx++) {
            long long ao = batchOffset(abatch, batchIdx, M * K);
            long long bo = batchOffset(bbatch, batchIdx, K * N);
            long long oo = batchIdx * M * N;
            for (long long i = 0; i < M; i++) {
                for (long long k = 0; k < K; k++) {
                    double aik = a.data[static_cast<size_t>(ao + i * K + k)];
                    const double* brow = &b.data[static_cast<size_t>(bo + k * N)];
                    double* orow = &out[static_cast<size_t>(oo + i * N)];
                    for (long long j = 0; j < N; j++) orow[j] += aik * brow[j];
                }
            }
        }
    }
    std::vector<long long> finalShape;
    if (aVec && bVec) finalShape = {};
    else if (aVec) { finalShape = batch; finalShape.push_back(N); }
    else if (bVec) { finalShape = batch; finalShape.push_back(M); }
    else finalShape = oshape;
    return makeTensor(finalShape, std::move(out), a.device);
}

long long normalizeAxis(long long axis, size_t ndim, const std::string& what, int line) {
    long long ax = axis < 0 ? axis + static_cast<long long>(ndim) : axis;
    if (ax < 0 || ax >= static_cast<long long>(ndim))
        throw RuntimeError(line, what + " axis " + std::to_string(axis) +
                                     " is out of range for a " +
                                     std::to_string(ndim) + "-D tensor (valid: " +
                                     std::to_string(-static_cast<long long>(ndim)) +
                                     " .. " + std::to_string(static_cast<long long>(ndim) - 1) + ")");
    return ax;
}

Value tensorReduce(const TensorData& t, long long axis, bool keepDim,
                          bool mean, int line) {
    if (t.shape.empty()) {
        if (axis != 0 && axis != -1)
            throw RuntimeError(line, "cannot reduce a scalar tensor along axis " +
                                         std::to_string(axis));
        return makeTensor(keepDim ? std::vector<long long>{1} : std::vector<long long>{},
                          t.data, t.device);
    }
    long long ax = normalizeAxis(axis, t.shape.size(), mean ? "mean" : "sum", line);
    if (mean && t.shape[static_cast<size_t>(ax)] == 0)
        throw RuntimeError(line, "mean of an empty tensor along axis " +
                                     std::to_string(ax) + " — there is nothing to average");
    std::vector<long long> oshape = t.shape;
    oshape[static_cast<size_t>(ax)] = 1;
    std::vector<double> out(static_cast<size_t>(tensorNumel(oshape)), 0.0);
    if (t.device == "gpu") {
        if (!vela_gpu::reduceSum(t, ax, oshape, out))
            throw RuntimeError(line, "GPU reduction could not run on the GPU backend");
    } else {
        auto istr = tensorStrides(t.shape);
        auto ostr = tensorStrides(oshape);
        std::vector<long long> coord(t.shape.size(), 0);
        long long total = tensorNumel(t.shape);
        for (long long flat = 0; flat < total; flat++) {
            long long tmp = flat;
            for (long long d = static_cast<long long>(t.shape.size()) - 1; d >= 0; d--) {
                coord[static_cast<size_t>(d)] = t.shape[static_cast<size_t>(d)] == 0
                    ? 0 : tmp % t.shape[static_cast<size_t>(d)];
                if (t.shape[static_cast<size_t>(d)] != 0) tmp /= t.shape[static_cast<size_t>(d)];
            }
            long long oo = 0;
            for (size_t d = 0; d < t.shape.size(); d++)
                if (static_cast<long long>(d) != ax) oo += coord[d] * ostr[d];
            (void)istr;
            out[static_cast<size_t>(oo)] += t.data[static_cast<size_t>(flat)];
        }
    }
    if (mean) {
        double denom = static_cast<double>(t.shape[static_cast<size_t>(ax)]);
        for (double& v : out) v /= denom;
    }
    if (!keepDim) oshape.erase(oshape.begin() + ax);
    return makeTensor(oshape, std::move(out), t.device);
}

Value tensorFromValue(const Value& v, const std::string& device, int line) {
    requireDevice(device, line);
    if (v.kind == Value::Kind::Tensor) {
        if (v.tensor->device == device) return v;
        return makeTensor(v.tensor->shape, v.tensor->data, device);
    }
    if (isNumeric(v)) return makeTensor({}, {numericToDouble(v)}, device);
    if (v.kind != Value::Kind::Arr)
        throw RuntimeError(line, "tensor(...) expects a number or nested arrays of "
                                     "numbers, got " + typeName(v) +
                                     " — example: tensor([[1, 2], [3, 4]])");
    std::vector<long long> shape;
    std::vector<double> data;
    std::function<void(const Value&, size_t)> walk = [&](const Value& x, size_t depth) {
        if (isNumeric(x)) {
            if (depth != shape.size())
                throw RuntimeError(line, "tensor(...) arrays must be rectangular — "
                                             "every row needs the same shape");
            data.push_back(numericToDouble(x));
            return;
        }
        if (x.kind != Value::Kind::Arr)
            throw RuntimeError(line, "tensor(...) expects only numbers inside, got " +
                                         typeName(x));
        if (depth == shape.size()) shape.push_back(static_cast<long long>(x.arr->size()));
        else if (shape[depth] != static_cast<long long>(x.arr->size()))
            throw RuntimeError(line, "tensor(...) arrays must be rectangular — row lengths "
                                         "differ (" + std::to_string(shape[depth]) + " vs " +
                                         std::to_string(x.arr->size()) + ")");
        for (const auto& e : *x.arr) walk(e, depth + 1);
    };
    walk(v, 0);
    return makeTensor(shape, std::move(data), device);
}

Value tensorToList(const TensorData& t) {
    std::function<Value(size_t, long long)> build = [&](size_t dim, long long offset) -> Value {
        if (dim == t.shape.size()) return Value::Num(t.data[static_cast<size_t>(offset)]);
        long long stride = 1;
        for (size_t i = dim + 1; i < t.shape.size(); i++) stride *= t.shape[i];
        auto arr = gcMake<std::vector<Value>>(GcKind::Arr);
        for (long long i = 0; i < t.shape[dim]; i++)
            arr->push_back(build(dim + 1, offset + i * stride));
        return Value::Arr(arr);
    };
    if (t.shape.empty()) return Value::Num(t.data.empty() ? 0 : t.data[0]);
    return build(0, 0);
}

std::vector<long long> parseShapeArg(const Value& v, const std::string& what, int line) {
    std::vector<long long> shape;
    auto one = [&](const Value& x) {
        long long entry = 0;
        if (!isNumeric(x) || !numericWholeClamped(x, entry) || entry < -1)
            throw RuntimeError(line, what + " shape entries must be whole numbers "
                                          "(or -1 to infer one dimension), got " +
                                          x.toString(false));
        if (entry > 100000000LL)
            throw RuntimeError(line, what + " shape entry " + x.toString(false) +
                                          " is too large (one dimension is capped at 100 million)");
        shape.push_back(entry);
    };
    if (isNumeric(v)) one(v);
    else if (v.kind == Value::Kind::Arr) {
        if (v.arr->size() > 8)
            throw RuntimeError(line, what + " supports at most 8 dimensions");
        for (const auto& e : *v.arr) one(e);
    } else {
        throw RuntimeError(line, what + " expects a shape like [32, 10], got " + typeName(v));
    }
    long long total = 1;
    for (long long d : shape) {
        if (d > 0) {
            total *= d;
            if (total > 268435456LL)
                throw RuntimeError(line, what + " shape " + tensorShapeText(shape) +
                                             " is too large (over 268 million numbers)");
        }
    }
    return shape;
}

Value applyBinary(const std::string& op, const Value& a, const Value& b, int line);
Value applyBinaryCode(int code, const std::string& op, const Value& a, const Value& b, int line) {
    if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
        double x = a.n, y = b.n;
        switch (code) {
            case OP_ADD: return Value::Num(x + y);
            case OP_SUB: return Value::Num(x - y);
            case OP_MUL: return Value::Num(x * y);
            case OP_DIV:
                if (y == 0.0) throw RuntimeError(line, "division by zero");
                return Value::Num(x / y);
            case OP_MOD:
                if (y == 0.0) throw RuntimeError(line, "modulo by zero");
                return Value::Num(std::fmod(x, y));
            case OP_POW: return Value::Num(std::pow(x, y));
            case OP_LT: return Value::Bool(x < y);
            case OP_LE: return Value::Bool(x <= y);
            case OP_GT: return Value::Bool(x > y);
            case OP_GE: return Value::Bool(x >= y);
            case OP_EQ: return Value::Bool(x == y);
            case OP_NE: return Value::Bool(x != y);
            default: break;
        }
    }
    return applyBinary(op, a, b, line);
}
Value applyBinary(const std::string& op, const Value& a, const Value& b, int line) {
    // Numeric fast path: the common case pays no dispatch cascade.
    if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num &&
        op.size() <= 2) {
        double x = a.n, y = b.n;
        if (op == "+") return Value::Num(x + y);
        if (op == "-") return Value::Num(x - y);
        if (op == "*") return Value::Num(x * y);
        if (op == "/") {
            if (y == 0.0) throw RuntimeError(line, "division by zero");
            return Value::Num(x / y);
        }
        if (op == "%") {
            if (y == 0.0) throw RuntimeError(line, "modulo by zero");
            return Value::Num(std::fmod(x, y));
        }
        if (op == "**") return Value::Num(std::pow(x, y));
        if (op == "<") return Value::Bool(x < y);
        if (op == "<=") return Value::Bool(x <= y);
        if (op == ">") return Value::Bool(x > y);
        if (op == ">=") return Value::Bool(x >= y);
        if (op == "==") return Value::Bool(x == y);
        if (op == "!=") return Value::Bool(x != y);
    }
    if (a.kind == Value::Kind::Bytes || b.kind == Value::Kind::Bytes) {
        bool both = a.kind == Value::Kind::Bytes && b.kind == Value::Kind::Bytes;
        if (op == "==") return Value::Bool(both && a.s == b.s);
        if (op == "!=") return Value::Bool(!(both && a.s == b.s));
        if (op == "in") {
            if (both) return Value::Bool(b.s.find(a.s) != std::string::npos);
            if (b.kind == Value::Kind::Bytes && isNumeric(a)) {
                long long want = 0;
                if (!numericWholeClamped(a, want) || want < 0 || want > 255)
                    throw TypeMismatchError(line, "'in' on bytes expects a byte value from 0 to 255 on the left — example: 104 in bytes\"hi\"");
                return Value::Bool(b.s.find(static_cast<char>(want)) != std::string::npos);
            }
            throw TypeMismatchError(line, "'in' on bytes expects a byte value or bytes on the left — examples: 104 in data, bytes\"hi\" in data");
        }
        if (!both)
            throw TypeMismatchError(line, "operator '" + op + "' cannot mix bytes with " +
                typeName(a.kind == Value::Kind::Bytes ? b : a) +
                " — convert first: to_text(data) for text, from_text(text) for bytes");
        if (op == "+") return Value::Bytes(a.s + b.s);
        if (op == "<")  return Value::Bool(a.s <  b.s);
        if (op == "<=") return Value::Bool(a.s <= b.s);
        if (op == ">")  return Value::Bool(a.s >  b.s);
        if (op == ">=") return Value::Bool(a.s >= b.s);
        throw TypeMismatchError(line, "operator '" + op + "' does not work on bytes — bytes support +, ==, !=, <, <=, >, >= and in");
    }
    if (op == "@") return tensorMatmul(a, b, line);
    if ((a.kind == Value::Kind::Tensor || b.kind == Value::Kind::Tensor) &&
        (op == "+" || op == "-" || op == "*" || op == "/" || op == "%" || op == "**") &&
        a.kind != Value::Kind::Str && b.kind != Value::Kind::Str)
        return tensorBinary(op, a, b, line);
    if ((a.kind == Value::Kind::Dec || b.kind == Value::Kind::Dec) &&
        op != "in" && op != "==" && op != "!=" &&
        a.kind != Value::Kind::Str && b.kind != Value::Kind::Str) {
        DecVal x, y;
        if (!toDecimal(a, x) || !toDecimal(b, y))
            throw TypeMismatchError(line, "operator '" + op + "' expects numbers (got " +
                                         typeName(a) + " and " + typeName(b) + ")");
        int sc = std::max(x.scale, y.scale);
        if (op == "+") return Value::Dec(DecVal{bigAdd(decAlign(x, sc).coeff, decAlign(y, sc).coeff), sc});
        if (op == "-") return Value::Dec(DecVal{bigSub(decAlign(x, sc).coeff, decAlign(y, sc).coeff), sc});
        if (op == "*") return Value::Dec(DecVal{bigMul(x.coeff, y.coeff), x.scale + y.scale});
        if (op == "/") {
            bool ok = false;
            DecVal r = decDiv(x, y, ok);
            if (!ok) throw RuntimeError(line, "division by zero");
            return Value::Dec(r);
        }
        if (op == "%") {
            if (y.coeff.sign == 0) throw RuntimeError(line, "modulo by zero");
            BigInt q, r;
            bigDivModMag(decAlign(x, sc).coeff, decAlign(y, sc).coeff, q, r);
            r.sign = r.mag.empty() ? 0 : x.coeff.sign;
            return Value::Dec(DecVal{r, sc});
        }
        if (op == "**") {
            if (decCmp(y, decRound(y, 0)) != 0)
                throw RuntimeError(line, "decimal ** needs a whole-number exponent — use num(x) ** num(y) for fractional powers");
            double yd = std::strtod(decToString(y).c_str(), nullptr);
            if (yd < -10000 || yd > 10000)
                throw RuntimeError(line, "decimal exponent out of range (-10000 to 10000)");
            DecVal r{BigInt{1, {1}}, 0};
            long long times = yd < 0 ? -(long long)yd : (long long)yd;
            for (long long i = 0; i < times; i++)
                r = DecVal{bigMul(r.coeff, x.coeff), r.scale + x.scale};
            if (yd < 0) {
                // Negative whole powers are reciprocals, never a
                // double detour and never a silent 0: exact when
                // the reciprocal terminates (2d ** -50 writes out
                // all 50 places), otherwise divided with enough
                // places for 12 significant digits however small
                // the answer is (3d ** -50 is 1.39...e-24, not 0).
                if (x.coeff.sign == 0)
                    throw RuntimeError(line, "0 to a negative power is division by zero — guard the base first, e.g.  when x != 0 { ... }");
                DecVal inv;
                int exact = decReciprocalExact(r, inv, 1000000);
                if (exact > 0) return Value::Dec(inv);
                if (exact < 0)
                    throw RuntimeError(line, "decimal negative power needs over a million decimal places to write exactly — use num(x) ** num(y) for an approximate answer");
                // Non-terminating: places past the leading zeros,
                // so the result always carries significant digits.
                long long digits = (long long)bigToString(r.coeff).size() -
                                   (r.coeff.sign < 0 ? 1 : 0);
                long long places = std::max((long long)r.scale + 12,
                                            digits - r.scale + 11);
                if (places > 1000000)
                    throw RuntimeError(line, "decimal negative power is too small to write with a million decimal places — use num(x) ** num(y) for an approximate answer");
                bool ok = false;
                inv = decDivPlaces(DecVal{BigInt{1, {1}}, 0}, r,
                                   static_cast<int>(places), ok);
                if (!ok) throw RuntimeError(line, "division by zero");
                return Value::Dec(inv);
            }
            return Value::Dec(r);
        }
        if (op == "<")  return Value::Bool(decCmp(x, y) < 0);
        if (op == "<=") return Value::Bool(decCmp(x, y) <= 0);
        if (op == ">")  return Value::Bool(decCmp(x, y) > 0);
        if (op == ">=") return Value::Bool(decCmp(x, y) >= 0);
        throw TypeMismatchError(line, "operator '" + op + "' does not work on decimals — convert with num(...) or bigint(...) first");
    }
    if ((a.kind == Value::Kind::Big || b.kind == Value::Kind::Big) &&
        op != "in" && op != "==" && op != "!=" &&
        a.kind != Value::Kind::Str && b.kind != Value::Kind::Str) {
        // Bigint arithmetic: exact with bigints and whole numbers;
        // a fractional/inf/nan partner falls back to double math.
        auto toBig = [](const Value& v, BigInt& out) -> bool {
            if (v.kind == Value::Kind::Big) { out = *v.big; return true; }
            if (v.kind == Value::Kind::Num) {
                bool ok = false;
                out = bigFromDouble(v.n, ok);
                return ok;
            }
            return false;
        };
        BigInt x, y;
        bool xBig = toBig(a, x), yBig = toBig(b, y);
        if (!xBig || !yBig) {
            if ((a.kind != Value::Kind::Big && a.kind != Value::Kind::Num) ||
                (b.kind != Value::Kind::Big && b.kind != Value::Kind::Num))
                throw TypeMismatchError(line, "operator '" + op + "' expects numbers (got " +
                                             typeName(a) + " and " + typeName(b) + ")");
            double dx = a.kind == Value::Kind::Big ? bigToDouble(*a.big) : a.n;
            double dy = b.kind == Value::Kind::Big ? bigToDouble(*b.big) : b.n;
            if (op == "+") return Value::Num(dx + dy);
            if (op == "-") return Value::Num(dx - dy);
            if (op == "*") return Value::Num(dx * dy);
            if (op == "/") {
                if (dy == 0.0) throw RuntimeError(line, "division by zero");
                return Value::Num(dx / dy);
            }
            if (op == "%") {
                if (dy == 0.0) throw RuntimeError(line, "modulo by zero");
                return Value::Num(std::fmod(dx, dy));
            }
            if (op == "**") return Value::Num(std::pow(dx, dy));
            if (op == "<")  return Value::Bool(dx < dy);
            if (op == "<=") return Value::Bool(dx <= dy);
            if (op == ">")  return Value::Bool(dx > dy);
            if (op == ">=") return Value::Bool(dx >= dy);
            throw TypeMismatchError(line, "operator '" + op + "' needs whole numbers — "
                                     "convert with bigint(...) or round(...) first");
        }
        if (op == "+") return Value::Big(bigAdd(x, y));
        if (op == "-") return Value::Big(bigSub(x, y));
        if (op == "*") return Value::Big(bigMul(x, y));
        if (op == "/" && (a.kind == Value::Kind::Num || b.kind == Value::Kind::Num)) {
            // One plain side means a plain answer: 10 / 4 is 2.5, so
            // 10 / 4n must not silently truncate to 2 (and 1 / 3n to
            // 0). Write both sides with n (10n / 4n) for the exact
            // truncating bigint quotient, or use decimal for exact
            // fractions. Modulo stays exact below: it loses nothing.
            double dx = a.kind == Value::Kind::Big ? bigToDouble(*a.big) : a.n;
            double dy = b.kind == Value::Kind::Big ? bigToDouble(*b.big) : b.n;
            if (dy == 0.0) throw RuntimeError(line, "division by zero");
            return Value::Num(dx / dy);
        }
        if (op == "/" || op == "%") {
            if (y.sign == 0)
                throw RuntimeError(line, op == "/" ? "division by zero" : "modulo by zero");
            BigInt q, r;
            bigDivModMag(x, y, q, r);
            if (op == "/") { q.sign = q.mag.empty() ? 0 : x.sign * y.sign; return Value::Big(q); }
            r.sign = r.mag.empty() ? 0 : x.sign;
            return Value::Big(r);
        }
        if (op == "**") {
            if (y.sign < 0)
                throw RuntimeError(line, "bigint ** needs a non-negative exponent — "
                                         "use num(x) ** num(y) for fractional powers");
            double yd = bigToDouble(y);
            if (yd > 10000000.0)
                throw RuntimeError(line, "bigint exponent is too large");
            bool ok = false;
            BigInt r = bigPow(x, (long long)yd, ok);
            if (!ok) throw RuntimeError(line, "bigint ** result would be over a million bits — too large");
            return Value::Big(r);
        }
        if (op == "<")  return Value::Bool(bigCmp(x, y) < 0);
        if (op == "<=") return Value::Bool(bigCmp(x, y) <= 0);
        if (op == ">")  return Value::Bool(bigCmp(x, y) > 0);
        if (op == ">=") return Value::Bool(bigCmp(x, y) >= 0);
        if (op == "&" || op == "|" || op == "^")
            return Value::Big(bigBitwise(x, y, op[0]));
        if (op == "<<" || op == ">>") {
            double yd = bigToDouble(y);
            if (y.sign < 0 || yd > 1000000.0)
                throw RuntimeError(line, "shift amount out of range — '" + op +
                                             "' shifts a bigint by 0 to 1000000");
            return Value::Big(op == "<<" ? bigShiftLeft(x, (long long)yd)
                                         : bigShiftRight(x, (long long)yd));
        }
        throw RuntimeError(line, "unknown operator '" + op + "'");
    }
    if (op == "in") {
        if (b.kind == Value::Kind::Flow)
            throw RuntimeError(line,
                "cannot test membership in a flow without consuming it "
                "— repeat over it, or spread it first: x in [...flow]");
        if (b.kind == Value::Kind::Tensor) {
            if (!isNumeric(a))
                throw TypeMismatchError(line, "'in' on a tensor expects a number on the left — example: 3 in tensor([1, 3])");
            double want = numericToDouble(a);
            for (double d : b.tensor->data)
                if (d == want) return Value::Bool(true);
            return Value::Bool(false);
        }
        // value in collection (readable membership)
        if (b.kind == Value::Kind::Arr) {
            for (const auto& v : *b.arr)
                if (valuesEqual(v, a)) return Value::Bool(true);
            return Value::Bool(false);
        }
        if (b.kind == Value::Kind::Str && a.kind == Value::Kind::Str)
            return Value::Bool(b.s.find(a.s) != std::string::npos);
        if (b.kind == Value::Kind::Map) {
            if (isSetMap(b))
                return Value::Bool(b.map->count(setKey(a)) > 0);
            if (a.kind == Value::Kind::Str)
                return Value::Bool(b.map->count(a.s) > 0);
            return Value::Bool(false);
        }
        if (b.kind == Value::Kind::Range && isNumeric(a)) {
            double av = numericToDouble(a);
            double step = b.rangeStep == 0 ? 1.0 : b.rangeStep;
            double lo = std::min(b.rangeStart, b.rangeEnd);
            double hi = std::max(b.rangeStart, b.rangeEnd);
            bool inside = b.rangeIncl ? (av >= lo && av <= hi)
                                      : (step > 0 ? (av >= lo && av < hi)
                                                  : (av > lo && av <= hi));
            if (!inside) return Value::Bool(false);
            double k = (av - b.rangeStart) / step;
            return Value::Bool(std::abs(k - std::round(k)) < 1e-9);
        }
        throw TypeMismatchError(line, "'in' expects a list, string, map, set, or range on the right — example: 3 in nums");
    }
    if (op == "+") {
        if (a.kind == Value::Kind::Nil || b.kind == Value::Kind::Nil)
            throw TypeMismatchError(line, "cannot use '+' with nil — check try_num(...) or make sure both sides have values");
        if (a.kind == Value::Kind::Str && b.kind == Value::Kind::Str) {
            std::string r;
            r.reserve(a.s.size() + b.s.size());
            r += a.s;
            r += b.s;
            return Value::Str(std::move(r));
        }
        if (a.kind == Value::Kind::Str || b.kind == Value::Kind::Str) {
            return Value::Str(a.toString(false) + b.toString(false));
        }
        if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
            return Value::Num(a.n + b.n);
        }
        throw TypeMismatchError(line, "operator '+' expects numbers or strings (got " + typeName(a) + " and " + typeName(b) + ")");
    }
    if (op == "==") return Value::Bool(valuesEqual(a, b));
    if (op == "!=") return Value::Bool(!valuesEqual(a, b));

    if (op == "<" || op == "<=" || op == ">" || op == ">=") {
        if (a.kind == Value::Kind::Num && b.kind == Value::Kind::Num) {
            if (op == "<")  return Value::Bool(a.n <  b.n);
            if (op == "<=") return Value::Bool(a.n <= b.n);
            if (op == ">")  return Value::Bool(a.n >  b.n);
            return Value::Bool(a.n >= b.n);
        }
        if (a.kind == Value::Kind::Str && b.kind == Value::Kind::Str) {
            if (op == "<")  return Value::Bool(a.s <  b.s);
            if (op == "<=") return Value::Bool(a.s <= b.s);
            if (op == ">")  return Value::Bool(a.s >  b.s);
            return Value::Bool(a.s >= b.s);
        }
        throw TypeMismatchError(line, "operator '" + op + "' expects two numbers or two strings (got " +
                                     typeName(a) + " and " + typeName(b) + ")");
    }

    if (a.kind == Value::Kind::Nil || b.kind == Value::Kind::Nil)
        throw TypeMismatchError(line, "cannot use '" + op + "' with nil — use try_num(...) and check for nil before math");
    if (a.kind != Value::Kind::Num || b.kind != Value::Kind::Num) {
        throw TypeMismatchError(line, "operator '" + op + "' expects numbers (got " + typeName(a) + " and " + typeName(b) + ")");
    }
    double x = a.n, y = b.n;
    if (op == "-")  return Value::Num(x - y);
    if (op == "*")  return Value::Num(x * y);
    if (op == "/") {
        if (y == 0.0) throw RuntimeError(line, "division by zero");
        return Value::Num(x / y);
    }
    if (op == "%") {
        if (y == 0.0) throw RuntimeError(line, "modulo by zero");
        return Value::Num(std::fmod(x, y));
    }
    if (op == "**") return Value::Num(std::pow(x, y));
    // Bitwise (operate on whole-number values only)
    long long ix = toBitwiseInt(x, line, op);
    long long iy = toBitwiseInt(y, line, op);
    if (op == "&")  return Value::Num(static_cast<double>(ix & iy));
    if (op == "|")  return Value::Num(static_cast<double>(ix | iy));
    if (op == "^")  return Value::Num(static_cast<double>(ix ^ iy));
    if (op == "<<") {
        if (iy < 0 || iy >= 63)
            throw RuntimeError(line, "shift amount out of range — '<<' shifts by a whole number from 0 to 62");
        if (ix < 0 || ix > (9223372036854775807LL >> iy))
            throw RuntimeError(line, "shift result is too large for 64-bit bitwise math");
        return Value::Num(static_cast<double>(ix << iy));
    }
    if (op == ">>") {
        if (iy < 0 || iy >= 63)
            throw RuntimeError(line, "shift amount out of range — '>>' shifts by a whole number from 0 to 62");
        return Value::Num(static_cast<double>(ix >> iy));
    }
    throw RuntimeError(line, "unknown operator '" + op + "'");
}

Value indexGet(const Value& obj, const Value& idx, int line) {
    if (obj.kind == Value::Kind::Flow)
        throw RuntimeError(line,
            "a flow cannot be indexed — pull values with repeat, "
            "flow.next(), or spread it: [...flow][0]");
    if (obj.kind == Value::Kind::Tensor) {
        const TensorData& t = *obj.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "a scalar tensor cannot be indexed — use item(t) for its number");
        long long i = indexValue(idx, line, "tensor");
        long long n = t.shape[0];
        if (i < 0) i += n;
        if (i < 0 || i >= n)
            throw RuntimeError(line, "tensor index " + std::to_string(i) +
                                         " out of bounds for shape " +
                                         tensorShapeText(t.shape) + " (valid: 0 .. " +
                                         std::to_string(n - 1) + ", or negative from the end)");
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        std::vector<double> sub(t.data.begin() + i * block,
                                t.data.begin() + (i + 1) * block);
        if (t.shape.size() == 1) return Value::Num(sub.empty() ? 0 : sub[0]);
        return makeTensor(std::vector<long long>(t.shape.begin() + 1, t.shape.end()),
                          std::move(sub), t.device);
    }
    if (obj.kind == Value::Kind::Arr) {
        long long i = indexValue(idx, line, "array");
        long long n = static_cast<long long>(obj.arr->size());
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "array index out of bounds (valid indices are 0 .. length-1, or negative from the end)");
        return (*obj.arr)[static_cast<size_t>(i)];
    }
    if (obj.kind == Value::Kind::Str) {
        long long i = indexValue(idx, line, "string");
        // Lazy offset cache: first index into a large string scans it
        // once, every later s[i] is O(1) (a full indexed pass used to
        // be O(n^2), rescanning and rebuilding all characters per i).
        long long n = static_cast<long long>(utf8CharCount(obj, true));
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "string index out of bounds");
        return Value::Str(utf8CharAt(obj, static_cast<size_t>(i)));
    }
    if (obj.kind == Value::Kind::Bytes) {
        long long i = indexValue(idx, line, "bytes");
        long long n = static_cast<long long>(obj.s.size());
        if (i < 0) i += n;
        if (i < 0 || i >= n)
            throw RuntimeError(line, "bytes index out of bounds (valid indices are 0 .. length-1, or negative from the end)");
        return Value::Num(static_cast<unsigned char>(obj.s[static_cast<size_t>(i)]));
    }
    if (obj.kind == Value::Kind::Map) {
        if (isSetMap(obj))
            throw RuntimeError(line, "a set cannot be indexed or destructured by position — "
                                     "sets have no order; use repeat x in s, or sorted(Set.to_list(s)) from std/set.vel first");
        if (idx.kind != Value::Kind::Str) throw RuntimeError(line, "map key must be a string");
        // Shaped values (record / enum payload / set) use dot access for
        // their fixed fields; ["..."] must not leak internals or read a
        // typo as nil.
        auto rit = obj.map->find("__record");
        if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "record '" + rit->second.s + "' fields use dot access, e.g. value." +
                                         idx.s + " — not value[\"" + idx.s + "\"]");
        auto tit = obj.map->find("__tag");
        if (tit != obj.map->end() && tit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "enum value '" + tit->second.s + "' fields use dot access, e.g. value." +
                                         idx.s + " — not value[\"" + idx.s + "\"]");
        if (isSetMap(obj))
            throw RuntimeError(line, "a set cannot be indexed — use contains(s, x) or repeat x in s");
        auto it = obj.map->find(idx.s);
        if (it == obj.map->end()) return Value::Nil();
        return it->second;
    }
    throw TypeMismatchError(line, "cannot index value of type " + typeName(obj));
}

void indexSet(Value& obj, const Value& idx, const Value& val, int line) {
    if (obj.kind == Value::Kind::Tensor) {
        TensorData& t = *obj.tensor;
        if (t.shape.empty())
            throw RuntimeError(line, "a scalar tensor cannot be index-assigned");
        long long i = indexValue(idx, line, "tensor");
        long long n = t.shape[0];
        if (i < 0) i += n;
        if (i < 0 || i >= n)
            throw RuntimeError(line, "tensor index out of bounds for shape " +
                                         tensorShapeText(t.shape));
        long long block = tensorNumel(t.shape) / (n == 0 ? 1 : n);
        if (t.shape.size() == 1) {
            if (!isNumeric(val))
                throw RuntimeError(line, "assigning into a 1-D tensor expects a number, got " +
                                             typeName(val));
            t.data[static_cast<size_t>(i)] = numericToDouble(val);
            return;
        }
        const TensorData& src = needTensor(val, "tensor row assignment", line);
        std::vector<long long> want(t.shape.begin() + 1, t.shape.end());
        if (src.shape != want)
            throw RuntimeError(line, "tensor row shape mismatch: this tensor needs a row of shape " +
                                         tensorShapeText(want) + ", got " +
                                         tensorShapeText(src.shape));
        std::copy(src.data.begin(), src.data.end(), t.data.begin() + i * block);
        return;
    }
    if (obj.kind == Value::Kind::Arr) {
        long long i = indexValue(idx, line, "array");
        long long n = static_cast<long long>(obj.arr->size());
        if (i < 0) i += n;
        if (i < 0 || i >= n) throw RuntimeError(line, "array index out of bounds (valid indices are 0 .. length-1, or negative from the end)");
        checkAnnotationMutation(obj, val, line, "index assignment");
        (*obj.arr)[static_cast<size_t>(i)] = val;
        return;
    }
    if (obj.kind == Value::Kind::Bytes)
        throw RuntimeError(line, "bytes cannot be changed in place — make new bytes instead, e.g. data[0:1] + bytes([65]) + data[2:]");
    if (obj.kind == Value::Kind::Map) {
        if (idx.kind != Value::Kind::Str) throw RuntimeError(line, "map key must be a string");
        // Index assignment must not bypass record field/type checks or
        // corrupt a set / enum payload's internal shape.
        auto rit = obj.map->find("__record");
        if (rit != obj.map->end() && rit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "record '" + rit->second.s + "' fields use dot access, e.g. value." +
                                         idx.s + " <- ... — not value[\"" + idx.s + "\"] <- ...");
        auto tit = obj.map->find("__tag");
        if (tit != obj.map->end() && tit->second.kind == Value::Kind::Str)
            throw RuntimeError(line, "enum value '" + tit->second.s + "' cannot be changed — make a new one instead");
        if (isSetMap(obj))
            throw RuntimeError(line, "a set cannot be index-assigned — use set_add(s, x) / set_remove(s, x)");
        checkAnnotationMutation(obj, val, line, "index assignment");
        (*obj.map)[idx.s] = val;
        return;
    }
    throw RuntimeError(line, "cannot index-assign value of type " + typeName(obj));
}

