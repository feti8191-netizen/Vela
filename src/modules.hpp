// ---------------------------------------------------------------------------
// Module loading (after Parser is defined)
// ---------------------------------------------------------------------------
// g_exeDir / g_embeddedFiles / g_embeddedMain are inline variables
// declared in vela.hpp (shared by the main, build and LSP units).
// Directory containing the vela executable, set in main(). Imports fall
// back to it last, so the std/ folder that sits beside the binary works
// from any project folder — no copying std/ or running from the repo root.

static bool isRegularFile(const std::string& p) {
    struct stat st;
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

static std::string canonicalPath(const std::string& p) {
    char* rp = realpath(p.c_str(), nullptr);
    if (!rp) return p;
    std::string out = rp;
    free(rp);
    return out;
}

EnvPtr Interpreter::loadModule(const std::string& path, int line) {
    // Resolution order for a relative import (absolute paths are used as-is):
    //   1. the importing file's folder   (existing behaviour, preserved)
    //   2. the current working directory (existing behaviour, preserved)
    //   3. each folder in VELA_PATH (colon-separated, like PATH)
    //   4. the folder containing the vela executable (finds std/ anywhere)
    std::vector<std::string> candidates;
    auto addCandidate = [&](const std::string& c) {
        if (std::find(candidates.begin(), candidates.end(), c) == candidates.end())
            candidates.push_back(c);
    };
    bool isStdPath = path.rfind("std/", 0) == 0;
    if (!path.empty() && path[0] == '/') {
        addCandidate(path);
    } else {
        if (!dirStack.empty()) addCandidate(dirStack.back() + "/" + path);
        // A std/ import must never be shadowed by a std/ folder that
        // merely happens to sit in the current working directory:
        // running a trusted script inside an untrusted checkout would
        // otherwise run the checkout's code as the standard library.
        // So for std/ the cwd is tried LAST, after the importing
        // file's folder, VELA_PATH and the folder beside the vela
        // executable (the real std/ wins whenever it exists there).
        if (!isStdPath) addCandidate(path);
        if (const char* vp = std::getenv("VELA_PATH")) {
            std::string rest = vp;
            while (!rest.empty()) {
                size_t colon = rest.find(':');
                std::string dir = rest.substr(0, colon);
                if (!dir.empty()) addCandidate(dir + "/" + path);
                if (colon == std::string::npos) break;
                rest = rest.substr(colon + 1);
            }
        }
        if (!g_exeDir.empty()) addCandidate(g_exeDir + "/" + path);
        if (isStdPath) addCandidate(path); // cwd last for std/ (above)
        // Short std import: import "money" as Money finds std/money.vel
        // beside the program, in the cwd, or beside the executable.
        if (path.find('/') == std::string::npos &&
            path.find('.') == std::string::npos) {
            std::string stdPath = "std/" + path + ".vel";
            if (!dirStack.empty()) addCandidate(dirStack.back() + "/" + stdPath);
            // cwd candidate goes last here too (see isStdPath above).
            if (const char* vp = std::getenv("VELA_PATH")) {
                std::string rest = vp;
                while (!rest.empty()) {
                    size_t colon = rest.find(':');
                    std::string dir = rest.substr(0, colon);
                    if (!dir.empty()) addCandidate(dir + "/" + stdPath);
                    if (colon == std::string::npos) break;
                    rest = rest.substr(colon + 1);
                }
            }
            if (!g_exeDir.empty()) addCandidate(g_exeDir + "/" + stdPath);
            addCandidate(stdPath);
        }
        // Local packages: packages/<path>, plus vela.toml dependencies
        // (name = "local/path" under [dependencies]). An installed
        // package is imported by name: import "mylib" finds
        // packages/mylib/mylib.vel, then packages/mylib/main.vel,
        // then packages/mylib.vel (S2).
        if (!isStdPath) {
            addCandidate("packages/" + path);
            if (path.find('.') == std::string::npos) {
                std::string leaf = path;
                size_t slash = leaf.find_last_of('/');
                if (slash != std::string::npos) leaf = leaf.substr(slash + 1);
                addCandidate("packages/" + path + "/" + leaf + ".vel");
                addCandidate("packages/" + path + "/main.vel");
                addCandidate("packages/" + path + ".vel");
            }
        }
        {
            std::vector<std::string> manifests = {"vela.toml"};
            if (!dirStack.empty()) manifests.push_back(dirStack.back() + "/vela.toml");
            for (const std::string& mf : manifests) {
                std::ifstream in(mf);
                if (!in) continue;
                std::string base = mf == "vela.toml" ? "." : dirStack.back();
                std::string line; bool inDeps = false;
                while (std::getline(in, line)) {
                    std::string t = line;
                    size_t a = t.find_first_not_of(" \t\r");
                    if (a == std::string::npos) continue;
                    t = t.substr(a);
                    if (!t.empty() && t[0] == '[') { inDeps = (t.rfind("[dependencies]", 0) == 0); continue; }
                    if (!inDeps) continue;
                    size_t eq = t.find('=');
                    if (eq == std::string::npos) continue;
                    std::string name = t.substr(0, eq);
                    size_t ne = name.find_last_not_of(" \t");
                    if (ne != std::string::npos) name = name.substr(0, ne + 1);
                    size_t q1 = t.find('"', eq), q2 = q1 == std::string::npos ? q1 : t.find('"', q1 + 1);
                    if (q1 == std::string::npos || q2 == std::string::npos) continue;
                    std::string depPath = t.substr(q1 + 1, q2 - q1 - 1);
                    // A version constraint (^1.0.0) is not a path: the
                    // installed copy under packages/ is the candidate.
                    bool constraint = !depPath.empty() &&
                        (depPath[0] == '^' || depPath[0] == '~' ||
                         depPath[0] == '>' || depPath[0] == '<' ||
                         depPath[0] == '=' || depPath == "*" ||
                         (std::isdigit((unsigned char)depPath[0]) &&
                          depPath.find('/') == std::string::npos &&
                          depPath.find('.') != std::string::npos));
                    if (constraint) continue;
                    std::string prefix = name + "/";
                    if (path == name) {
                        // import "mylib" with mylib = "../mylib": the
                        // entry point inside the dependency folder
                        // (or the dependency file itself).
                        addCandidate(base + "/" + depPath + "/" + name + ".vel");
                        addCandidate(base + "/" + depPath + "/main.vel");
                        addCandidate(base + "/" + depPath);
                    }
                    if (path.rfind(prefix, 0) == 0) {
                        addCandidate(base + "/" + depPath + "/" + path.substr(prefix.size()));
                        addCandidate(base + "/" + depPath + "/" + path);
                    }
                }
            }
        }
    }

    // Standalone apps carry their modules inside the executable.
    if (g_embeddedFiles.count(path)) {
        auto cached = moduleCache.find(path);
        if (cached != moduleCache.end()) return cached->second;
        if (loadingModules.count(path))
            throw RuntimeError(line, "circular import of module '" + path + "'");
        EnvPtr modEnv = makeEnv(builtins);
        dirStack.push_back(".");
        fileStack.push_back(path);
        loadingModules.insert(path);
        try {
            Lexer lex(g_embeddedFiles[path]);
            Parser parser(lex.scan());
            auto prog = parser.parseProgram();
            size_t deferMark = defers.size();
            size_t checkMark = pendingChecks.size();
            try {
                for (auto& st : prog) st->exec(modEnv, *this);
            } catch (...) {
                // Module top-level defer: plain + when-failed run.
                std::exception_ptr orig = std::current_exception();
                pendingChecks.resize(checkMark);
                rethrowWithDefer(orig, runDefers(deferMark, true));
            }
            if (auto e = runDefers(deferMark, false)) std::rethrow_exception(e);
        } catch (...) {
            dirStack.pop_back(); fileStack.pop_back();
            loadingModules.erase(path);
            throw;
        }
        dirStack.pop_back(); fileStack.pop_back();
        loadingModules.erase(path);
        moduleCache[path] = modEnv;
        modulePaths[modEnv.get()] = path;
        return modEnv;
    }

    std::string full;
    for (const std::string& c : candidates) {
        if (!isRegularFile(c)) continue; // a folder is not a module
        full = canonicalPath(c);
        break;
    }
    if (full.empty()) {
        std::string searched;
        for (size_t i = 0; i < candidates.size(); i++) {
            if (i) searched += ", ";
            searched += candidates[i];
        }
        throw RuntimeError(line, "cannot open module '" + path +
                           "' (searched: " + searched + ")");
    }

    auto it = moduleCache.find(full);
    if (it != moduleCache.end()) return it->second;
    if (loadingModules.count(full))
        throw RuntimeError(line, "circular import of module '" + path + "'");

    std::string src;
    {
        // Close the file before executing the module: holding it open
        // while nested imports run leaked one fd per import level, so
        // deep chains died with a misleading "cannot open module".
        std::ifstream in(full, std::ios::binary);
        if (!in) throw RuntimeError(line, "cannot open module '" + path + "'");
        std::stringstream ss; ss << in.rdbuf();
        src = ss.str();
    }

    std::string dir = ".";
    size_t slash = full.find_last_of('/');
    if (slash != std::string::npos && slash > 0) dir = full.substr(0, slash);
    else if (slash == 0) dir = "/";

    EnvPtr modEnv = makeEnv(builtins);
    dirStack.push_back(dir);
    fileStack.push_back(full);
    loadingModules.insert(full);
    try {
        Lexer lex(src);
        Parser parser(lex.scan());
        auto prog = parser.parseProgram();
        {
            size_t deferMark = defers.size();
            size_t checkMark = pendingChecks.size();
            try {
                for (auto& s : prog) {
                    s->exec(modEnv, *this);
                    if (returning) { returning = false; throw ReturnSignal{returnValue}; }
                }
            } catch (...) {
                // Module top-level defer: plain + when-failed run; a
                // failed module's check blocks are dropped.
                std::exception_ptr orig = std::current_exception();
                pendingChecks.resize(checkMark);
                rethrowWithDefer(orig, runDefers(deferMark, true));
            }
            if (auto e = runDefers(deferMark, false)) std::rethrow_exception(e);
        }
    } catch (const ParseError& e) {
        loadingModules.erase(full);
        dirStack.pop_back();
        fileStack.pop_back();
        // A syntax error in a module is a runtime failure of the import:
        // name the module and its line, and let try/catch catch it.
        throw RuntimeError(line, "in module '" + path + "' line " +
                           std::to_string(e.line) + ": " + e.what());
    } catch (const RuntimeError& e) {
        loadingModules.erase(full);
        dirStack.pop_back();
        fileStack.pop_back();
        if (std::string(e.what()).rfind("in module '", 0) == 0) throw;
        throw RuntimeError(line, "in module '" + path + "' line " +
                           std::to_string(e.line) + ": " + e.what());
    } catch (...) {
        loadingModules.erase(full);
        dirStack.pop_back();
        fileStack.pop_back();
        throw;
    }
    loadingModules.erase(full);
    dirStack.pop_back();
    fileStack.pop_back();
    moduleCache[full] = modEnv;
    modulePaths[modEnv.get()] = full;
    return modEnv;
}

