static int velaMain(int argc, char** argv) {
#if !defined(_WIN32)
    // A client that resets a connection (or a child that closes its
    // stdin) must never kill the interpreter with SIGPIPE; writes to
    // dead sockets/pipes fail with EPIPE and are handled as errors.
    std::signal(SIGPIPE, SIG_IGN);
#endif
    {
        // Folder containing this executable, for the import fallback above.
        std::string exe;
#if defined(__linux__)
        char buf[4096];
        ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) { buf[n] = '\0'; exe = buf; }
#elif defined(__APPLE__)
        char buf[4096];
        uint32_t size = sizeof(buf);
        if (_NSGetExecutablePath(buf, &size) == 0) exe = buf;
#endif
        if (exe.empty() && argc > 0 && argv[0]) exe = argv[0];
        size_t slash = exe.find_last_of('/');
        if (slash != std::string::npos)
            g_exeDir = slash == 0 ? "/" : exe.substr(0, slash);
    }
    // A standalone app (vela build) runs its bundled program; any
    // arguments belong to the program.
    {
        std::string selfPath = argv[0] ? argv[0] : "";
#if defined(__linux__)
        char buf[4096];
        ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) { buf[n] = '\0'; selfPath = buf; }
#endif
        if (!selfPath.empty() && loadEmbeddedApp(selfPath)) {
            for (int i = 1; i < argc; i++) g_programArgs.push_back(argv[i]);
            return runSource(g_embeddedFiles[g_embeddedMain], false,
                             g_exeDir.empty() ? "." : g_exeDir,
                             g_embeddedMain);
        }
    }
    // Leading VM flags: vela --vm|--no-vm|--vm-stats <verb|file> ...
    while (argc >= 2) {
        std::string a = argv[1];
        if (a == "--vm") g_vmMode = 1;
        else if (a == "--no-vm") g_vmMode = 0;
        else if (a == "--vm-stats") g_vmStats = true;
        else break;
        argv++;
        argc--;
    }
    // Verbs: check / test / -e / - (stdin)
    if (argc >= 2) {
        std::string verb = argv[1];
        auto readFile = [](const std::string& p, std::string& out) -> bool {
            struct stat rst;
            if (::stat(p.c_str(), &rst) == 0 && S_ISDIR(rst.st_mode))
                return false; // a folder is not a program file
            std::ifstream in(p);
            if (!in) return false;
            std::stringstream ss; ss << in.rdbuf(); out = ss.str(); return true;
        };
        // Per-subcommand --help (S10): `vela pkg --help`, `vela check
        // --help`, ... print that verb's usage to stdout and exit 0,
        // like the top-level --help. Also `vela pkg add --help`.
        if ((verb == "pkg" || verb == "check" || verb == "fmt" ||
             verb == "test" || verb == "build" || verb == "debug" ||
             verb == "lsp") &&
            argc >= 3 && (std::string(argv[2]) == "--help" ||
                          std::string(argv[2]) == "-h" ||
                          (verb == "pkg" && argc >= 4 &&
                           (std::string(argv[3]) == "--help" ||
                            std::string(argv[3]) == "-h")))) {
            if (verb == "pkg")
                std::cout << "vela pkg — packages (vela.toml + vela.lock, code in packages/)\n"
                             "  vela pkg init [name]                    create vela.toml\n"
                             "  vela pkg add <name> <local-path>        copy a local folder/file into packages/<name>\n"
                             "  vela pkg add <name>@<constraint>        install from the registry (VELA_REGISTRY folder or https:// URL)\n"
                             "  vela pkg add <git-url|archive-url> [name]  fetch into packages/<name>\n"
                             "  vela pkg search [term]                  search the registry index\n"
                             "  vela pkg list                           dependencies + installed packages\n"
                             "  vela pkg update [name]                  refresh local/git packages\n"
                             "  vela pkg remove <name>                  remove packages/<name>, its dependency and lock entry\n"
                             "  vela pkg publish [registry-dir|https://registry]  pack this project into a registry\n"
                             "  vela pkg audit [registry-dir]           verify registry, lock and installed trees\n"
                             "  VELA_REGISTRY=https://host/path         hosted registry (index.txt + artifacts/ over HTTPS;\n"
                             "                                          plain http:// only for 127.0.0.1/localhost; no central\n"
                             "                                          Vela registry exists yet — point it at your own server)\n"
                             "  VELA_REGISTRY_TOKEN=<token>             bearer token sent only when publishing to a hosted registry\n"
                             "  import \"<name>\" as Name;               use an installed package by name\n";
            else if (verb == "check")
                std::cout << "vela check <file.vel> [--strict] [--checks]\n"
                             "  Static diagnostics without running: undefined variables and\n"
                             "  := redeclaration and non-exhaustive matches are errors (exit 1);\n"
                             "  unreachable arms and contract warnings exit 0 unless --strict.\n"
                             "  --checks runs the file and its check blocks instead.\n";
            else if (verb == "fmt")
                std::cout << "vela fmt <file.vel>... [--check]   format in place (idempotent); --check only reports\n";
            else if (verb == "test")
                std::cout << "vela test [dir|file.vel]   run *_test.vel / test_*.vel / check-block files, checks on\n";
            else if (verb == "build")
                std::cout << "vela build app.vel --name MyApp [--icon icon.png]   standalone app\n";
            else if (verb == "debug")
                std::cout << "vela debug <file.vel> --break N   debugger (step/next/locals/stack)\n";
            else
                std::cout << "vela lsp   language server for editors (stdio)\n";
            return 0;
        }
        // --tokens with -e, in either order (S10).
        if ((verb == "--tokens" && argc >= 4 && std::string(argv[2]) == "-e") ||
            (verb == "-e" && argc >= 4 && std::string(argv[2]) == "--tokens")) {
            std::string code = verb == "--tokens" ? argv[3] : argv[3];
            setSource(code);
            try {
                Lexer lex(code);
                for (const auto& tok : lex.scan())
                    std::cout << tok.line << "\t" << tok.lexeme << "\n";
            } catch (const ParseError& e) {
                reportError("parse error", e.line, e.what(), e.col);
                return 1;
            }
            return 0;
        }
        if (verb == "debug") {
            std::string file;
            bool dbgArgsOnly = false;
            for (int i = 2; i < argc; i++) {
                std::string a = argv[i];
                if (dbgArgsOnly) { g_programArgs.push_back(a); continue; }
                if (a == "--") { dbgArgsOnly = true; continue; }
                if (a == "--break" || a.rfind("--break=", 0) == 0) {
                    std::string numText;
                    if (a == "--break") {
                        if (i + 1 >= argc) { std::cerr << "error: --break needs a line number above 0\n"; return 1; }
                        numText = argv[++i];
                    } else numText = a.substr(8);
                    char* endp = nullptr;
                    long n = std::strtol(numText.c_str(), &endp, 10);
                    if (!endp || *endp != '\0' || n <= 0 || n > 100000000) {
                        std::cerr << "error: --break needs a line number above 0\n"; return 1;
                    }
                    g_debugBreaks.insert((int)n);
                }
                else if (file.empty()) file = a;
                else g_programArgs.push_back(a);
            }
            if (file.empty()) { std::cerr << "error: vela debug needs a file: vela debug program.vel --break 5\n"; return 1; }
            std::string src;
            if (!readFile(file, src)) { std::cerr << "error: cannot open " << file << "\n"; return 1; }
            g_debug = true;
            if (g_debugBreaks.empty()) g_debugBreaks.insert(1);
            std::string dir = ".";
            auto slash = file.find_last_of("/\\");
            if (slash != std::string::npos) dir = file.substr(0, slash);
            return runSource(src, false, dir, file);
        }
        if (verb == "build") return buildApp(argc, argv);
        if (verb == "lsp") {
            if (argc > 2) {
                std::cerr << "error: vela lsp takes no arguments (it speaks LSP on stdin/stdout)\n";
                return 1;
            }
            return runLsp();
        }
        if (verb == "fmt") {
            bool checkOnly = false;
            std::vector<std::string> files;
            for (int i = 2; i < argc; i++) {
                std::string a = argv[i];
                if (a == "--check") checkOnly = true;
                else if (a.size() > 1 && a[0] == '-') {
                    std::cerr << "error: unknown option '" << a
                              << "' for vela fmt (only --check)\n"; return 1;
                }
                else files.push_back(a);
            }
            if (files.empty()) { std::cerr << "error: vela fmt needs a file: vela fmt program.vel [--check]\n"; return 1; }
            int bad = 0;
            for (auto& f : files) {
                std::string src;
                if (f == "-") { std::stringstream ss; ss << std::cin.rdbuf(); src = ss.str(); }
                else if (!readFile(f, src)) { std::cerr << "error: cannot open " << f << "\n"; bad++; continue; }
                // Validate syntax first: never format a broken program.
                std::string probe = src;
                if (probe.rfind("#!", 0) == 0) {
                    size_t nl = probe.find('\n');
                    probe = nl == std::string::npos ? std::string() : "\n" + probe.substr(nl + 1);
                }
                try {
                    Lexer lex(probe); Parser parser(lex.scan()); parser.parseProgram();
                } catch (const ParseError& e) {
                    std::cerr << f << ": "; setSource(probe); reportError("parse error", e.line, e.what(), e.col);
                    bad++; continue;
                }
                std::string formatted = formatSource(src);
                if (f == "-") { std::cout << formatted; continue; }
                if (checkOnly) {
                    if (formatted != src) { std::cout << "needs formatting: " << f << "\n"; bad++; }
                    else std::cout << "ok " << f << "\n";
                } else if (formatted != src) {
                    // Format through a symlink: renaming over the link
                    // would replace it with a plain file and leave the
                    // real target unformatted.
                    std::string target = f;
                    {
                        struct stat lst;
                        if (::lstat(f.c_str(), &lst) == 0 && S_ISLNK(lst.st_mode)) {
                            char resolved[PATH_MAX];
                            if (realpath(f.c_str(), resolved)) target = resolved;
                        }
                    }
                    // TOOL-07: write a temp file beside the target,
                    // check it, then rename over — an interruption
                    // or full disk never truncates the source.
                    std::string tmp = target + ".vela-fmt-tmp-" +
                                      std::to_string((long long)::getpid());
                    bool wrote = false;
                    {
                        std::ofstream out(tmp, std::ios::binary);
                        out << formatted;
                        out.flush();
                        wrote = out.good();
                    }
                    struct stat st;
                    if (wrote && ::stat(target.c_str(), &st) == 0)
                        ::chmod(tmp.c_str(), st.st_mode & 0777);
                    if (!wrote || std::rename(tmp.c_str(), target.c_str()) != 0) {
                        std::remove(tmp.c_str());
                        std::cerr << "error: could not write " << f << "\n";
                        bad++; continue;
                    }
                    std::cout << "formatted " << f << "\n";
                } else {
                    std::cout << "ok " << f << "\n";
                }
            }
            return bad ? 1 : 0;
        }
        if (verb == "pkg") {
            // Packages: fetch code from outside into packages/, like
            // pip/npm do — but there is no central Vela registry yet,
            // so you give the address (a registry folder or https://
            // registry you run, a git repo, or a .zip/.tar.gz file).
            // vela.lock records exactly what was fetched.
            std::string sub = argc >= 3 ? argv[2] : "";
            {
                int maxArgs = -1;
                if (sub == "list") maxArgs = 3;
                else if (sub == "init" || sub == "search" ||
                         sub == "remove" || sub == "update" ||
                         sub == "publish" || sub == "audit") maxArgs = 4;
                else if (sub == "add") maxArgs = 5;
                if (maxArgs >= 0 && argc > maxArgs) {
                    std::cerr << "error: unexpected argument '" << argv[maxArgs]
                              << "' for vela pkg " << sub << "\n";
                    return 1;
                }
            }
            auto shellQuote = [](const std::string& s) {
                std::string out = "'";
                for (char c : s) {
                    if (c == '\'') out += "'\\''";
                    else out += c;
                }
                return out + "'";
            };
            auto runCmd = [&](const std::string& cmd) {
                return std::system(cmd.c_str());
            };
            // Package names become paths under packages/, so a name is
            // one path component and nothing else: no slashes, no "..",
            // no leading dot or dash (which tools read as options).
            // Every name is checked — typed, from a registry index,
            // from a dependency list, and from vela.lock (SEC-05).
            auto validPkgName = [](const std::string& n) {
                if (n.empty() || n.size() > 128) return false;
                if (!std::isalnum((unsigned char)n[0])) return false;
                if (n.find("..") != std::string::npos) return false;
                if (n.back() == '.') return false;
                for (unsigned char c : n)
                    if (!std::isalnum(c) && c != '_' && c != '-' && c != '.')
                        return false;
                return true;
            };
            auto badName = [&](const std::string& n) {
                std::cerr << "error: bad package name '" << n
                          << "' — names use letters, digits, - _ . and "
                             "must start with a letter or digit\n";
                return 1;
            };
            // Remote sources must be authenticated transport: https or
            // ssh-style git@. Plain http:// is refused (SEC-11) —
            // except loopback, which never leaves this machine and is
            // how a local registry server is developed/tested.
            auto isLoopbackUrl = [](const std::string& url) {
                size_t scheme = url.find("://");
                if (scheme == std::string::npos) return false;
                std::string rest = url.substr(scheme + 3);
                size_t slash = rest.find('/');
                std::string authority = slash == std::string::npos
                    ? rest : rest.substr(0, slash);
                size_t at = authority.rfind('@');
                if (at != std::string::npos) authority = authority.substr(at + 1);
                std::string host = authority;
                if (!host.empty() && host[0] == '[') {
                    size_t close = host.find(']');
                    host = close == std::string::npos ? host
                                                      : host.substr(1, close - 1);
                } else {
                    size_t colon = host.rfind(':');
                    if (colon != std::string::npos) host = host.substr(0, colon);
                }
                for (char& c : host) c = (char)std::tolower((unsigned char)c);
                return host == "127.0.0.1" || host == "localhost" ||
                       host == "::1";
            };
            auto insecureSource = [&](const std::string& src) {
                return src.rfind("http://", 0) == 0 && !isLoopbackUrl(src);
            };
            auto lockAppend = [&](const std::string& name,
                                  const std::string& source,
                                  const std::string& revision) {
                std::string lock;
                readFile("vela.lock", lock);
                std::string kept;
                std::istringstream in(lock);
                std::string line;
                while (std::getline(in, line))
                    if (line.rfind(name + " ", 0) != 0) kept += line + "\n";
                kept += name + " " + source + " " + revision + "\n";
                std::ofstream out("vela.lock");
                out << kept;
            };

            // ---- Manifest/lock coherence helpers (S2) ----------------
            // Every add form writes vela.toml [dependencies] AND
            // vela.lock AND packages/<name> together; remove/update/
            // audit/list all read the same three places, so a local
            // dependency is never a write-only manifest line again.
            auto trimCopy = [](const std::string& t) {
                size_t a = t.find_first_not_of(" \t\r");
                size_t b = t.find_last_not_of(" \t\r");
                return a == std::string::npos ? std::string()
                                              : t.substr(a, b - a + 1);
            };
            std::function<std::map<std::string, std::string>()> manifestDeps =
                [&]() {
                std::map<std::string, std::string> deps;
                std::string manifest;
                if (!readFile("vela.toml", manifest)) return deps;
                std::string cur;
                std::istringstream in(manifest);
                std::string line;
                while (std::getline(in, line)) {
                    std::string t = trimCopy(line);
                    if (t.size() >= 2 && t.front() == '[' && t.back() == ']') {
                        cur = t.substr(1, t.size() - 2);
                        continue;
                    }
                    if (cur != "dependencies") continue;
                    size_t eq = t.find('=');
                    if (eq == std::string::npos) continue;
                    std::string k = trimCopy(t.substr(0, eq));
                    std::string v = trimCopy(t.substr(eq + 1));
                    if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
                        v = v.substr(1, v.size() - 2);
                    if (!k.empty()) deps[k] = v;
                }
                return deps;
            };
            auto ensureManifest = [&]() {
                std::string manifest;
                if (readFile("vela.toml", manifest)) return manifest;
                std::error_code ec;
                std::string base =
                    std::filesystem::current_path(ec).filename().string();
                std::string name;
                for (unsigned char c : base)
                    name += (std::isalnum(c) || c == '_' || c == '-' || c == '.')
                                ? (char)c : '-';
                if (name.empty() || !std::isalnum((unsigned char)name[0]))
                    name = "my-vela-project";
                manifest = "[package]\nname = \"" + name +
                           "\"\nversion = \"0.1.0\"\n\n[dependencies]\n";
                std::ofstream out("vela.toml");
                out << manifest;
                return manifest;
            };
            // Set (or replace) one [dependencies] entry, section-aware:
            // a same-named key in [package] is never touched.
            auto setManifestDep = [&](const std::string& name,
                                      const std::string& value) {
                std::string manifest = ensureManifest();
                std::string kept, cur, line;
                bool inDeps = false, wrote = false;
                std::istringstream in(manifest);
                while (std::getline(in, line)) {
                    std::string t = trimCopy(line);
                    if (t.size() >= 2 && t.front() == '[' && t.back() == ']') {
                        if (inDeps && !wrote) {
                            kept += name + " = \"" + value + "\"\n";
                            wrote = true;
                        }
                        cur = t.substr(1, t.size() - 2);
                        inDeps = cur == "dependencies";
                        kept += line + "\n";
                        continue;
                    }
                    if (inDeps) {
                        size_t eq = t.find('=');
                        if (eq != std::string::npos &&
                            trimCopy(t.substr(0, eq)) == name)
                            continue; // replaced below
                    }
                    kept += line + "\n";
                }
                if (!wrote) {
                    if (kept.find("[dependencies]") == std::string::npos)
                        kept += "\n[dependencies]\n";
                    kept += name + " = \"" + value + "\"\n";
                }
                std::ofstream out("vela.toml");
                out << kept;
            };
            auto removeManifestDep = [&](const std::string& name) {
                std::string manifest;
                if (!readFile("vela.toml", manifest)) return false;
                std::string kept, cur, line;
                bool removed = false;
                std::istringstream in(manifest);
                while (std::getline(in, line)) {
                    std::string t = trimCopy(line);
                    if (t.size() >= 2 && t.front() == '[' && t.back() == ']')
                        cur = t.substr(1, t.size() - 2);
                    else if (cur == "dependencies") {
                        size_t eq = t.find('=');
                        if (eq != std::string::npos &&
                            trimCopy(t.substr(0, eq)) == name) {
                            removed = true;
                            continue;
                        }
                    }
                    kept += line + "\n";
                }
                if (removed) {
                    std::ofstream out("vela.toml");
                    out << kept;
                }
                return removed;
            };
            auto removeLockEntry = [&](const std::string& name) {
                std::string lock;
                if (!readFile("vela.lock", lock)) return false;
                std::string kept, line;
                bool removed = false;
                std::istringstream in(lock);
                while (std::getline(in, line)) {
                    if (line.rfind(name + " ", 0) == 0) { removed = true; continue; }
                    kept += line + "\n";
                }
                if (removed) {
                    std::ofstream out("vela.lock");
                    out << kept;
                }
                return removed;
            };
            // Deterministic hash of an installed tree (sorted relative
            // paths + bytes; .git excluded), recorded in vela.lock for
            // local packages so audit can see tampering with the
            // installed copy, not only with a registry artifact.
            std::function<std::string(const std::string&)> treeHash =
                [&](const std::string& root) {
                std::vector<std::pair<std::string, std::string>> files;
                std::error_code ec;
                if (isRegularFile(root)) {
                    std::string bytes;
                    readFile(root, bytes);
                    files.push_back({root, bytes});
                } else {
                    for (auto it = std::filesystem::recursive_directory_iterator(
                             root, std::filesystem::directory_options::skip_permission_denied, ec);
                         !ec && it != std::filesystem::recursive_directory_iterator();
                         it.increment(ec)) {
                        std::filesystem::path rel =
                            it->path().lexically_relative(root);
                        if (!rel.empty() && rel.begin()->string() == ".git") {
                            if (it->is_directory(ec)) it.disable_recursion_pending();
                            continue;
                        }
                        if (!it->is_regular_file(ec) || it->is_symlink(ec)) continue;
                        std::string bytes;
                        if (readFile(it->path().string(), bytes))
                            files.push_back({rel.generic_string(), bytes});
                    }
                }
                std::sort(files.begin(), files.end());
                std::string joined;
                for (auto& f : files) {
                    joined += f.first;
                    joined += '\0';
                    joined += f.second;
                    joined += '\0';
                }
                return "tree:sha256:" + vela_sha::hex(vela_sha::digest(joined));
            };
            // Copy a local folder (or single .vel file) into
            // packages/<name>. Symlinks are refused, .git is skipped:
            // an installed package must not point outside itself.
            auto installLocal = [&](const std::string& name,
                                    const std::string& src,
                                    std::string& err) -> bool {
                std::string dest = "packages/" + name;
                std::error_code ec;
                struct stat st;
                if (::stat(src.c_str(), &st) != 0) {
                    err = "dependency path does not exist: " + src;
                    return false;
                }
                std::filesystem::remove_all(dest, ec);
                ec.clear();
                std::filesystem::create_directories(dest, ec);
                if (S_ISREG(st.st_mode)) {
                    std::string bytes;
                    if (!readFile(src, bytes)) {
                        err = "cannot read " + src;
                        return false;
                    }
                    std::ofstream out(dest + "/" + name + ".vel",
                                      std::ios::binary);
                    out << bytes;
                    return out.good();
                }
                for (auto it = std::filesystem::recursive_directory_iterator(
                         src, std::filesystem::directory_options::skip_permission_denied, ec);
                     !ec && it != std::filesystem::recursive_directory_iterator();
                     it.increment(ec)) {
                    std::filesystem::path rel = it->path().lexically_relative(src);
                    if (!rel.empty() && rel.begin()->string() == ".git") {
                        if (it->is_directory(ec)) it.disable_recursion_pending();
                        continue;
                    }
                    if (it->is_symlink(ec)) {
                        err = "refusing symlink in local package: " +
                              it->path().string();
                        std::filesystem::remove_all(dest, ec);
                        return false;
                    }
                    std::filesystem::path target =
                        std::filesystem::path(dest) / rel;
                    if (it->is_directory(ec)) {
                        std::filesystem::create_directories(target, ec);
                    } else if (it->is_regular_file(ec)) {
                        std::filesystem::create_directories(
                            target.parent_path(), ec);
                        std::string bytes;
                        if (!readFile(it->path().string(), bytes)) {
                            err = "cannot read " + it->path().string();
                            std::filesystem::remove_all(dest, ec);
                            return false;
                        }
                        std::ofstream out(target, std::ios::binary);
                        out << bytes;
                        if (!out) {
                            err = "cannot write " + target.string();
                            std::filesystem::remove_all(dest, ec);
                            return false;
                        }
                    }
                }
                if (ec) {
                    err = "cannot copy " + src + ": " + ec.message();
                    return false;
                }
                return true;
            };
            auto isConstraint = [](const std::string& v) {
                return !v.empty() &&
                    (v[0] == '^' || v[0] == '~' || v[0] == '>' ||
                     v[0] == '<' || v[0] == '=' || v == "*" ||
                     (std::isdigit((unsigned char)v[0]) &&
                      v.find('/') == std::string::npos &&
                      v.find('.') != std::string::npos));
            };
            auto lockEncode = [](std::string v) {
                std::string out;
                for (char c : v) {
                    if (c == '%') out += "%25";
                    else if (c == ' ') out += "%20";
                    else out += c;
                }
                return out;
            };
            auto lockDecode = [](const std::string& v) {
                std::string out;
                for (size_t i = 0; i < v.size(); i++) {
                    if (v.compare(i, 3, "%20") == 0) { out += ' '; i += 2; }
                    else if (v.compare(i, 3, "%25") == 0) { out += '%'; i += 2; }
                    else out += v[i];
                }
                return out;
            };

            // ---- Hosted registry client -------------------------------
            // The same index.txt + artifacts/<name>-<version>.zip a
            // local registry folder holds, served over HTTP(S):
            //   GET  <base>/index.txt                  the index
            //   GET  <base>/artifacts/<name>-<ver>.zip the artifact
            //   PUT  <base>/artifacts/<name>-<ver>.zip publish upload
            //   POST <base>/publish                    one index line
            // A server must refuse to overwrite a published artifact
            // or index entry with different bytes (409); identical
            // republishes are idempotent. The client verifies the
            // index SHA-256 before extracting anything, and sends
            // VELA_REGISTRY_TOKEN as a bearer token on publish only.
            // There is no central Vela registry; <base> is a server
            // the user runs or trusts. Plain http:// is loopback-only.
            std::string registryError;
            int hostedTempCounter = 0;
            auto hostedBase = [&](const std::string& value,
                                  std::string& base) -> bool {
                // True when value is a URL at all; base is the
                // normalized base, or registryError says why not.
                if (value.find("://") == std::string::npos) return false;
                base = value;
                while (base.size() > 8 && base.back() == '/') base.pop_back();
                bool https = base.rfind("https://", 0) == 0;
                bool http = base.rfind("http://", 0) == 0;
                if (!https && !http) {
                    registryError = "error: registry address '" + value +
                        "' must start with https:// (or http://127.0.0.1 "
                        "for a local server)";
                    base.clear();
                    return true;
                }
                if (http && !isLoopbackUrl(base)) {
                    registryError = "error: plain http:// registry '" + value +
                        "' is refused — use https:// so the index and "
                        "packages cannot be tampered with (http:// is "
                        "only allowed for 127.0.0.1/localhost)";
                    base.clear();
                    return true;
                }
                std::string rest = base.substr(base.find("://") + 3);
                if (rest.empty() || rest[0] == '/' ||
                    base.find_first_of(" \t\r\n'\"?#") != std::string::npos ||
                    rest.find('@') < rest.find('/')) {
                    registryError = "error: registry address '" + value +
                        "' is not a plain https://host[/path] address "
                        "(no user, query or fragment)";
                    base.clear();
                    return true;
                }
                return true;
            };
            // One HTTP request through curl (the same transport the
            // https archive download already uses; certificates are
            // verified by curl, redirects are not followed — a
            // registry answers directly). Returns false only when
            // the request itself could not run; an HTTP error status
            // is reported through status/response.
            std::function<bool(const std::string&, const std::string&,
                               const std::string&, bool,
                               const std::vector<std::pair<std::string, std::string>>&,
                               std::string&, int&, std::string&)>
            hostedRequest = [&](const std::string& method,
                                const std::string& url,
                                const std::string& body, bool hasBody,
                                const std::vector<std::pair<std::string, std::string>>& headers,
                                std::string& response, int& status,
                                std::string& err) -> bool {
                response.clear();
                status = 0;
                err.clear();
                std::error_code tec;
                std::filesystem::path tmpDir =
                    std::filesystem::temp_directory_path(tec);
                if (tec) tmpDir = ".";
                std::string stem = (tmpDir / ("vela-pkg-" +
                    std::to_string((long long)::getpid()) + "-" +
                    std::to_string(hostedTempCounter++))).string();
                std::string respPath = stem + ".resp";
                std::string statusPath = stem + ".status";
                std::string errPath = stem + ".err";
                std::string bodyPath = stem + ".body";
                std::string cfgPath = stem + ".cfg";
                auto cleanup = [&]() {
                    std::remove(respPath.c_str());
                    std::remove(statusPath.c_str());
                    std::remove(errPath.c_str());
                    std::remove(bodyPath.c_str());
                    std::remove(cfgPath.c_str());
                };
                if (!headers.empty()) {
                    // Headers go in a private curl config file, not
                    // on the command line: a bearer token in argv
                    // would be visible to every process listing.
                    std::ofstream cfg(cfgPath, std::ios::binary);
                    std::error_code pec;
                    std::filesystem::permissions(
                        cfgPath,
                        std::filesystem::perms::owner_read |
                            std::filesystem::perms::owner_write,
                        std::filesystem::perm_options::replace, pec);
                    for (auto& h : headers) {
                        std::string line = h.first + ": " + h.second;
                        std::string escaped;
                        for (char c : line) {
                            if (c == '\\' || c == '"') escaped += '\\';
                            escaped += c;
                        }
                        cfg << "header = \"" << escaped << "\"\n";
                    }
                    cfg.flush();
                    if (!cfg) {
                        err = "cannot stage request headers in " + cfgPath;
                        cleanup();
                        return false;
                    }
                }
                if (hasBody) {
                    std::ofstream out(bodyPath, std::ios::binary);
                    out << body;
                    out.flush();
                    if (!out) {
                        err = "cannot stage the upload in " + bodyPath;
                        cleanup();
                        return false;
                    }
                }
                std::string proto = url.rfind("https://", 0) == 0
                    ? "=https" : "=http";
                std::string cmd = "curl -sS --max-time 120 "
                    "--max-filesize 536870912 --proto '" + proto + "' "
                    "-X " + method + " -o " + shellQuote(respPath) +
                    " -w '%{http_code}'";
                if (!headers.empty())
                    cmd += " -K " + shellQuote(cfgPath);
                if (hasBody)
                    cmd += " --data-binary " + shellQuote("@" + bodyPath);
                cmd += " " + shellQuote(url) + " > " +
                       shellQuote(statusPath) + " 2> " +
                       shellQuote(errPath);
                int rc = runCmd(cmd);
                std::string statusText, errText;
                readFile(statusPath, statusText);
                readFile(errPath, errText);
                status = std::atoi(statusText.c_str());
                readFile(respPath, response);
                cleanup();
                if (rc != 0 || status == 0) {
                    err = trimCopy(errText);
                    if (err.empty())
                        err = "curl could not reach " + url +
                              " (hosted registries need curl and network)";
                    return false;
                }
                return true;
            };
            auto publishHeaders = [&](const std::string& contentType,
                                      std::vector<std::pair<std::string, std::string>>& headers,
                                      std::string& err) -> bool {
                headers.push_back({"Content-Type", contentType});
                const char* token = std::getenv("VELA_REGISTRY_TOKEN");
                if (token && token[0]) {
                    std::string t = token;
                    if (t.find_first_of(" \t\r\n") != std::string::npos) {
                        err = "VELA_REGISTRY_TOKEN contains whitespace — "
                              "it must be one plain token";
                        return false;
                    }
                    headers.push_back({"Authorization", "Bearer " + t});
                }
                return true;
            };

            // Local registry: an index.txt (VELA_REGISTRY dir, else
            // ~/.vela/registry — never a ./registry in the project,
            // which a cloned repo could plant) with lines:
            //   name version source [dep@constraint,dep2@constraint]
            // source is a local folder or git/https address. A hosted
            // registry serves these same bytes over HTTP(S) (above);
            // no central registry exists yet and none is faked.
            struct RegEntry { std::string name, version, source, deps, hash, dir; };
            auto registryEntries = [&]() {
                std::vector<RegEntry> out;
                registryError.clear();
                // Hosted registry: VELA_REGISTRY is a URL, the index
                // is fetched, and relative artifact sources resolve
                // against the base — never against the local disk.
                if (const char* e = std::getenv("VELA_REGISTRY")) {
                    std::string base;
                    if (hostedBase(e, base)) {
                        if (base.empty()) return out;
                        std::string index, err;
                        int status = 0;
                        if (!hostedRequest("GET", base + "/index.txt", "",
                                           false,
                                           {{"Accept", "text/plain"}},
                                           index, status, err)) {
                            registryError = "error: fetching the registry "
                                "index from " + base + "/index.txt failed: " + err;
                            return out;
                        }
                        if (status != 200) {
                            registryError = "error: registry at " + base +
                                " answered status " + std::to_string(status) +
                                " for /index.txt — is that a Vela registry?";
                            return out;
                        }
                        std::string origin = base.substr(
                            0, base.find('/', base.find("://") + 3));
                        std::istringstream in(index);
                        std::string line;
                        while (std::getline(in, line)) {
                            if (line.empty() || line[0] == '#') continue;
                            std::istringstream parts(line);
                            RegEntry entry;
                            if (!(parts >> entry.name >> entry.version >>
                                  entry.source))
                                continue;
                            parts >> entry.deps >> entry.hash;
                            entry.dir = base;
                            if (entry.source.find("://") == std::string::npos &&
                                entry.source.rfind("git@", 0) != 0) {
                                // A relative source must stay under
                                // the registry base: no ".." climbs.
                                bool climbs = false;
                                std::istringstream segs(entry.source);
                                std::string seg;
                                while (std::getline(segs, seg, '/'))
                                    if (seg == "..") climbs = true;
                                if (climbs) continue;
                                entry.source = (!entry.source.empty() &&
                                                entry.source[0] == '/')
                                    ? origin + entry.source
                                    : base + "/" + entry.source;
                            }
                            out.push_back(entry);
                        }
                        if (out.empty())
                            registryError = "error: registry index at " +
                                base + "/index.txt lists no packages yet";
                        return out;
                    }
                }
                std::vector<std::string> dirs;
                // Only a registry the user named: a ./registry folder
                // inside a cloned repo must not silently become the
                // package source (SEC-05/11).
                if (const char* e = std::getenv("VELA_REGISTRY")) dirs.push_back(e);
                if (const char* h = std::getenv("HOME"))
                    dirs.push_back(std::string(h) + "/.vela/registry");
                for (auto& d : dirs) {
                    std::string text;
                    if (!readFile(d + "/index.txt", text)) continue;
                    std::istringstream in(text);
                    std::string line;
                    while (std::getline(in, line)) {
                        if (line.empty() || line[0] == '#') continue;
                        std::istringstream parts(line);
                        RegEntry e;
                        if (parts >> e.name >> e.version >> e.source) {
                            parts >> e.deps >> e.hash;
                            e.dir = d;
                            // Artifact sources are registry-relative
                            // ("artifacts/name-1.0.0.zip") so a registry
                            // works from any cwd (S2). Older indexes
                            // baked in a cwd-relative path; resolve
                            // those against the registry folder too.
                            if (e.source.find("://") == std::string::npos &&
                                (e.source.empty() || e.source[0] != '/')) {
                                std::string probe;
                                if (!readFile(e.source, probe)) {
                                    if (readFile(d + "/" + e.source, probe))
                                        e.source = d + "/" + e.source;
                                    else {
                                        size_t slash = e.source.find_last_of('/');
                                        std::string base = slash == std::string::npos
                                            ? e.source : e.source.substr(slash + 1);
                                        if (readFile(d + "/artifacts/" + base, probe))
                                            e.source = d + "/artifacts/" + base;
                                    }
                                }
                            }
                            out.push_back(e);
                        }
                    }
                    if (!out.empty()) break;
                }
                return out;
            };
            auto parseVer = [](const std::string& v, long long out[3]) {
                out[0] = out[1] = out[2] = 0;
                std::istringstream in(v);
                std::string part; int i = 0;
                while (std::getline(in, part, '.') && i < 3)
                    out[i++] = std::atoll(part.c_str());
            };
            auto verCmp = [&](const std::string& a, const std::string& b) {
                long long x[3], y[3]; parseVer(a, x); parseVer(b, y);
                for (int i = 0; i < 3; i++)
                    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
                return 0;
            };
            std::function<bool(const std::string&, const std::string&)> satisfies =
                [&](const std::string& version, const std::string& con) {
                if (con.empty() || con == "*") return true;
                if (con.rfind("^", 0) == 0) {
                    std::string base = con.substr(1);
                    long long b[3]; parseVer(base, b);
                    std::string hi = b[0] > 0
                        ? std::to_string(b[0] + 1) + ".0.0"
                        : "0." + std::to_string(b[1] + 1) + ".0";
                    return verCmp(version, base) >= 0 && verCmp(version, hi) < 0;
                }
                if (con.rfind("~", 0) == 0) {
                    std::string base = con.substr(1);
                    long long b[3]; parseVer(base, b);
                    std::string hi = std::to_string(b[0]) + "." +
                                     std::to_string(b[1] + 1) + ".0";
                    return verCmp(version, base) >= 0 && verCmp(version, hi) < 0;
                }
                for (const char* op : {">=", "<=", ">", "<", "="}) {
                    size_t n = std::strlen(op);
                    if (con.rfind(op, 0) == 0) {
                        int c = verCmp(version, con.substr(n));
                        std::string o = op;
                        if (o == ">=") return c >= 0;
                        if (o == "<=") return c <= 0;
                        if (o == ">") return c > 0;
                        if (o == "<") return c < 0;
                        return c == 0;
                    }
                }
                return verCmp(version, con) == 0;
            };
            // Local registry publish/audit: the proof that a hosted
            // registry would only need to serve these same bytes.
            // publish packs the project into a deterministic zip
            // under <registry>/artifacts/, records its SHA-256 in
            // index.txt, and refuses to replace a published
            // name+version with different bytes. audit re-checks the
            // index, every artifact hash, archive safety, the
            // manifest inside each zip, and this project's vela.lock.
            auto registryDir = [&](const std::string& given) {
                if (!given.empty()) return given;
                if (const char* e = std::getenv("VELA_REGISTRY")) return std::string(e);
                if (const char* h = std::getenv("HOME"))
                    return std::string(h) + "/.vela/registry";
                return std::string();
            };
            auto manifestField = [](const std::string& text, const std::string& section,
                                    const std::string& key) {
                std::string cur;
                std::istringstream in(text);
                std::string line;
                while (std::getline(in, line)) {
                    std::string t = line;
                    size_t a = t.find_first_not_of(" \t\r");
                    size_t b = t.find_last_not_of(" \t\r");
                    t = a == std::string::npos ? "" : t.substr(a, b - a + 1);
                    if (t.size() >= 2 && t.front() == '[' && t.back() == ']') {
                        cur = t.substr(1, t.size() - 2);
                        continue;
                    }
                    if (cur != section) continue;
                    size_t eq = t.find('=');
                    if (eq == std::string::npos) continue;
                    std::string k = t.substr(0, eq);
                    size_t ka = k.find_first_not_of(" \t");
                    size_t kb = k.find_last_not_of(" \t");
                    k = ka == std::string::npos ? "" : k.substr(ka, kb - ka + 1);
                    if (k != key) continue;
                    std::string v = t.substr(eq + 1);
                    size_t va = v.find_first_not_of(" \t");
                    size_t vb = v.find_last_not_of(" \t\r");
                    v = va == std::string::npos ? "" : v.substr(va, vb - va + 1);
                    if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
                        v = v.substr(1, v.size() - 2);
                    return v;
                }
                return std::string();
            };
            auto validVersion = [](const std::string& v) {
                int parts = 0;
                std::istringstream in(v);
                std::string part;
                while (std::getline(in, part, '.')) {
                    if (part.empty()) return false;
                    for (unsigned char c : part) if (!std::isdigit(c)) return false;
                    parts++;
                }
                return parts == 3;
            };
            if (sub == "publish") {
                std::string dir = registryDir(argc >= 4 ? argv[3] : "");
                if (dir.empty()) {
                    std::cerr << "error: no registry folder — pass one: vela pkg publish <registry-dir> (or set VELA_REGISTRY)\n";
                    return 1;
                }
                std::string publishBase;
                bool hostedPublish = hostedBase(dir, publishBase);
                if (hostedPublish && publishBase.empty()) {
                    std::cerr << registryError << "\n";
                    return 1;
                }
                std::string manifest;
                if (!readFile("vela.toml", manifest)) {
                    std::cerr << "error: no vela.toml here — run: vela pkg init\n";
                    return 1;
                }
                std::string name = manifestField(manifest, "package", "name");
                std::string version = manifestField(manifest, "package", "version");
                if (!validPkgName(name)) return badName(name);
                if (!validVersion(version)) {
                    std::cerr << "error: [package] version '" << version
                              << "' is not a version like 1.2.3\n";
                    return 1;
                }
                // Collect project files deterministically. Build
                // output, fetched packages and VCS data never ship;
                // symlinks are refused rather than followed.
                std::vector<std::pair<std::string, std::string>> files;
                std::error_code ec;
                std::filesystem::path regAbs =
                    std::filesystem::weakly_canonical(std::filesystem::absolute(dir, ec), ec);
                for (auto it = std::filesystem::recursive_directory_iterator(
                         ".", std::filesystem::directory_options::skip_permission_denied, ec);
                     !ec && it != std::filesystem::recursive_directory_iterator();
                     it.increment(ec)) {
                    std::filesystem::path rel = it->path().lexically_relative(".");
                    std::string relText = rel.generic_string();
                    std::string first = rel.begin()->generic_string();
                    if (first == ".git" || first == "packages" || first == "__pycache__" ||
                        first == "node_modules") {
                        if (it->is_directory(ec)) it.disable_recursion_pending();
                        continue;
                    }
                    std::filesystem::path abs =
                        std::filesystem::weakly_canonical(std::filesystem::absolute(it->path(), ec), ec);
                    if (abs.generic_string().rfind(regAbs.generic_string() + "/", 0) == 0 ||
                        abs == regAbs) {
                        if (it->is_directory(ec)) it.disable_recursion_pending();
                        continue;
                    }
                    if (it->is_symlink(ec)) {
                        std::cerr << "error: refusing to publish symlink '" << relText << "'\n";
                        return 1;
                    }
                    if (!it->is_regular_file(ec)) continue;
                    std::string ext = rel.extension().generic_string();
                    bool include = ext == ".vel" || ext == ".toml" || ext == ".md" ||
                                   ext == ".txt" || rel.filename() == "LICENSE";
                    if (!include) continue;
                    std::string why;
                    if (!vela_archive::safeName(relText, why)) {
                        std::cerr << "error: cannot publish '" << relText << "' (" << why << ")\n";
                        return 1;
                    }
                    std::string bytes;
                    if (!readFile(it->path().string(), bytes)) {
                        std::cerr << "error: cannot read '" << relText << "'\n";
                        return 1;
                    }
                    files.push_back({relText, bytes});
                }
                bool hasVel = false;
                for (auto& f : files)
                    if (f.first.size() > 4 && f.first.substr(f.first.size() - 4) == ".vel")
                        hasVel = true;
                if (!hasVel) {
                    std::cerr << "error: nothing to publish — no .vel files in this project\n";
                    return 1;
                }
                std::sort(files.begin(), files.end());
                std::string zip = vela_archive::zipMake(files);
                std::string hash = "sha256:" + vela_sha::hex(vela_sha::digest(zip));
                if (!hostedPublish)
                    std::filesystem::create_directories(dir + "/artifacts", ec);
                std::string artifactName = name + "-" + version + ".zip";
                std::string artifact = dir + "/artifacts/" + artifactName;
                std::string existing;
                if (readFile(artifact, existing)) {
                    std::string oldHash = "sha256:" + vela_sha::hex(vela_sha::digest(existing));
                    if (oldHash != hash) {
                        std::cerr << "error: " << name << " " << version
                                  << " is already published with different bytes — bump the version\n";
                        return 1;
                    }
                    // Identical bytes: still make sure the index
                    // names this artifact (it may have been lost).
                    std::string index;
                    readFile(dir + "/index.txt", index);
                    if (index.find(name + " " + version + " ") == std::string::npos) {
                        std::ofstream idx(dir + "/index.txt", std::ios::app);
                        idx << name << " " << version << " artifacts/"
                            << artifactName << " - " << hash << "\n";
                    }
                    std::cout << name << " " << version << " already published (identical bytes)\n";
                    return 0;
                }
                // Dependencies that look like version constraints
                // travel in the index; local-path deps do not.
                std::string deps;
                {
                    std::string cur;
                    std::istringstream in(manifest);
                    std::string line;
                    while (std::getline(in, line)) {
                        std::string t = line;
                        size_t a = t.find_first_not_of(" \t\r");
                        size_t b = t.find_last_not_of(" \t\r");
                        t = a == std::string::npos ? "" : t.substr(a, b - a + 1);
                        if (t.size() >= 2 && t.front() == '[' && t.back() == ']') {
                            cur = t.substr(1, t.size() - 2);
                            continue;
                        }
                        if (cur != "dependencies") continue;
                        size_t eq = t.find('=');
                        if (eq == std::string::npos) continue;
                        std::string depName = t.substr(0, eq);
                        size_t ka = depName.find_first_not_of(" \t");
                        size_t kb = depName.find_last_not_of(" \t");
                        depName = ka == std::string::npos ? "" : depName.substr(ka, kb - ka + 1);
                        std::string val = manifestField(manifest, "dependencies", depName);
                        bool constraint = !val.empty() &&
                            (val[0] == '^' || val[0] == '~' || val[0] == '>' ||
                             val[0] == '<' || val[0] == '=' || val == "*" ||
                             std::isdigit((unsigned char)val[0]));
                        if (validPkgName(depName) && constraint) {
                            if (!deps.empty()) deps += ",";
                            deps += depName + "@" + val;
                        }
                    }
                }
                if (hostedPublish) {
                    // Upload the artifact first, then record it in
                    // the index: an interrupted publish can leave an
                    // unindexed artifact (harmless, retrying is
                    // idempotent), never an index entry pointing at
                    // bytes that are not there.
                    std::string artifactUrl = publishBase + "/artifacts/" +
                                              artifactName;
                    std::vector<std::pair<std::string, std::string>> headers;
                    std::string herr;
                    if (!publishHeaders("application/zip", headers, herr)) {
                        std::cerr << "error: " << herr << "\n";
                        return 1;
                    }
                    headers.push_back({"X-Vela-Sha256", hash});
                    std::string response, err;
                    int status = 0;
                    if (!hostedRequest("PUT", artifactUrl, zip, true,
                                       headers, response, status, err)) {
                        std::cerr << "error: uploading " << artifactUrl
                                  << " failed: " << err << "\n";
                        return 1;
                    }
                    if (status == 409) {
                        std::cerr << "error: " << name << " " << version
                                  << " is already published with different "
                                     "bytes — bump the version\n";
                        return 1;
                    }
                    if (status != 200 && status != 201) {
                        std::cerr << "error: registry at " << publishBase
                                  << " answered status " << status
                                  << " uploading " << artifactName;
                        std::string note = trimCopy(response);
                        if (!note.empty())
                            std::cerr << ": " << note.substr(0, 200);
                        std::cerr << "\n";
                        return 1;
                    }
                    std::string indexLine = name + " " + version +
                        " artifacts/" + artifactName + " " +
                        (deps.empty() ? "-" : deps) + " " + hash + "\n";
                    headers.clear();
                    if (!publishHeaders("text/plain", headers, herr)) {
                        std::cerr << "error: " << herr << "\n";
                        return 1;
                    }
                    if (!hostedRequest("POST", publishBase + "/publish",
                                       indexLine, true, headers,
                                       response, status, err)) {
                        std::cerr << "error: recording " << name << " "
                                  << version << " in the registry index "
                                     "failed: " << err
                                  << " (the artifact uploaded; publish "
                                     "again to finish)\n";
                        return 1;
                    }
                    if (status == 409) {
                        std::cerr << "error: " << name << " " << version
                                  << " is already in the registry index "
                                     "with different bytes — bump the version\n";
                        return 1;
                    }
                    if (status != 200 && status != 201) {
                        std::cerr << "error: registry at " << publishBase
                                  << " answered status " << status
                                  << " recording the index entry";
                        std::string note = trimCopy(response);
                        if (!note.empty())
                            std::cerr << ": " << note.substr(0, 200);
                        std::cerr << " (the artifact uploaded; publish "
                                     "again to finish)\n";
                        return 1;
                    }
                    std::cout << "published " << name << " " << version
                              << " -> " << artifactUrl << "\n  " << hash
                              << "\n  install it: VELA_REGISTRY="
                              << publishBase << " vela pkg add " << name
                              << "@^" << version << "\n";
                    return 0;
                }
                {
                    std::ofstream out(artifact, std::ios::binary);
                    if (!out) {
                        std::cerr << "error: cannot write " << artifact << "\n";
                        return 1;
                    }
                    out << zip;
                }
                {
                    std::string index;
                    readFile(dir + "/index.txt", index);
                    std::ofstream out(dir + "/index.txt", std::ios::app);
                    // Registry-relative artifact path: the index must
                    // work from any working directory (S2).
                    out << name << " " << version << " artifacts/"
                        << artifactName << " "
                        << (deps.empty() ? "-" : deps) << " " << hash << "\n";
                }
                std::cout << "published " << name << " " << version << " -> " << artifact
                          << "\n  " << hash << "\n  install it: VELA_REGISTRY=" << dir
                          << " vela pkg add " << name << "@^" << version << "\n";
                return 0;
            }
            if (sub == "audit") {
                std::string dir = registryDir(argc >= 4 ? argv[3] : "");
                int problems = 0, checked = 0;
                auto problem = [&](const std::string& msg) {
                    std::cerr << "audit: " << msg << "\n";
                    problems++;
                };
                std::string index;
                std::string auditBase;
                bool hostedAudit = hostedBase(dir, auditBase);
                bool haveIndex = false;
                if (hostedAudit && auditBase.empty()) {
                    problem(registryError);
                } else if (hostedAudit) {
                    std::string err;
                    int status = 0;
                    if (!hostedRequest("GET", auditBase + "/index.txt", "",
                                       false, {{"Accept", "text/plain"}},
                                       index, status, err))
                        problem("fetching the registry index from " +
                                auditBase + "/index.txt failed: " + err);
                    else if (status != 200)
                        problem("registry at " + auditBase +
                                " answered status " +
                                std::to_string(status) + " for /index.txt");
                    else
                        haveIndex = true;
                } else if (!dir.empty()) {
                    haveIndex = readFile(dir + "/index.txt", index);
                }
                if (haveIndex) {
                    std::unordered_set<std::string> seen;
                    std::istringstream in(index);
                    std::string line;
                    while (std::getline(in, line)) {
                        if (line.empty() || line[0] == '#') continue;
                        std::istringstream parts(line);
                        std::string name, version, source, deps, hash;
                        if (!(parts >> name >> version >> source)) {
                            problem("malformed index line: " + line);
                            continue;
                        }
                        parts >> deps >> hash;
                        checked++;
                        if (!validPkgName(name)) problem("bad package name '" + name + "' in index");
                        if (!validVersion(version))
                            problem(name + " has bad version '" + version + "' in index");
                        if (!seen.insert(name + "@" + version).second)
                            problem("duplicate index entry " + name + " " + version);
                        if (insecureSource(source))
                            problem(name + " " + version + " uses plain http:// source");
                        bool isZip = source.size() > 4 &&
                                     source.substr(source.size() - 4) == ".zip";
                        if (isZip && (hostedAudit ||
                                      source.find("://") == std::string::npos)) {
                            std::string bytes;
                            if (hostedAudit) {
                                std::string url = source;
                                if (source.find("://") == std::string::npos) {
                                    std::string origin = auditBase.substr(
                                        0, auditBase.find(
                                               '/', auditBase.find("://") + 3));
                                    url = (!source.empty() && source[0] == '/')
                                        ? origin + source
                                        : auditBase + "/" + source;
                                }
                                std::string err;
                                int status = 0;
                                if (insecureSource(url) ||
                                    !hostedRequest("GET", url, "", false,
                                                   {}, bytes, status, err) ||
                                    status != 200) {
                                    problem(name + " " + version +
                                            " artifact unreachable: " + url);
                                    continue;
                                }
                            } else if (!readFile(source, bytes) &&
                                !readFile(dir + "/" + source, bytes)) {
                                size_t slash = source.find_last_of('/');
                                std::string base = slash == std::string::npos
                                    ? source : source.substr(slash + 1);
                                if (!readFile(dir + "/artifacts/" + base, bytes)) {
                                    problem(name + " " + version + " artifact missing: " + source);
                                    continue;
                                }
                            }
                            if (!hash.empty()) {
                                std::string actual =
                                    "sha256:" + vela_sha::hex(vela_sha::digest(bytes));
                                if (actual != hash)
                                    problem(name + " " + version +
                                            " hash mismatch — artifact changed after publish");
                            } else {
                                problem(name + " " + version + " has no recorded hash in index");
                            }
                            std::vector<vela_archive::ZipEntry> entries;
                            std::string err;
                            if (!vela_archive::zipParse(bytes, entries, err)) {
                                problem(name + " " + version + " unsafe/corrupt zip: " + err);
                                continue;
                            }
                            bool manifestOk = false;
                            for (auto& e : entries) {
                                if (e.name != "vela.toml") continue;
                                std::string data;
                                if (vela_archive::zipEntryData(bytes, e, data, err) &&
                                    manifestField(data, "package", "name") == name &&
                                    manifestField(data, "package", "version") == version)
                                    manifestOk = true;
                            }
                            if (!manifestOk)
                                problem(name + " " + version +
                                        " zip has no vela.toml matching its index entry");
                        }
                    }
                } else if (argc >= 4 && !hostedAudit) {
                    problem("no index.txt in registry folder " + dir);
                }
                // This project's lock: every entry must be present,
                // safely named, and (for archives) hash-true.
                std::string lock;
                if (readFile("vela.lock", lock) && !lock.empty()) {
                    std::istringstream in(lock);
                    std::string line;
                    while (std::getline(in, line)) {
                        std::istringstream parts(line);
                        std::string name, source, revision;
                        if (!(parts >> name >> source >> revision)) continue;
                        checked++;
                        if (!validPkgName(name)) {
                            problem("bad package name '" + name + "' in vela.lock");
                            continue;
                        }
                        struct stat st {};
                        bool installed =
                            ::stat(("packages/" + name).c_str(), &st) == 0;
                        if (!installed)
                            problem(name + " is in vela.lock but packages/" + name + " is missing");
                        // Installed-tree truth (S2): tampering with a
                        // file under packages/ must fail audit, not
                        // only tampering with the registry artifact.
                        if (installed &&
                            revision.rfind("tree:sha256:", 0) == 0) {
                            if (treeHash("packages/" + name) != revision)
                                problem(name + " installed tree under packages/" +
                                        name + " no longer matches vela.lock "
                                        "(modified after install; vela pkg update " +
                                        name + " to refresh)");
                        }
                        if (revision.rfind("sha256:", 0) == 0 &&
                            source.size() > 4 &&
                            source.substr(source.size() - 4) == ".zip" &&
                            (source.find("://") == std::string::npos ||
                             source.rfind("https://", 0) == 0 ||
                             source.rfind("http://", 0) == 0)) {
                            std::string bytes;
                            std::string srcPath = lockDecode(source);
                            if (srcPath.rfind("https://", 0) == 0 ||
                                srcPath.rfind("http://", 0) == 0) {
                                std::string err;
                                int status = 0;
                                if (insecureSource(srcPath) ||
                                    !hostedRequest("GET", srcPath, "",
                                                   false, {}, bytes,
                                                   status, err) ||
                                    status != 200) {
                                    problem(name + " archive unreachable: " +
                                            srcPath);
                                    bytes.clear();
                                }
                            } else if (!readFile(srcPath, bytes) &&
                                       !dir.empty() && !hostedAudit)
                                readFile(dir + "/" + srcPath, bytes);
                            if (!bytes.empty() &&
                                "sha256:" + vela_sha::hex(vela_sha::digest(bytes)) != revision)
                                problem(name + " archive no longer matches the hash in vela.lock");
                            if (installed && !bytes.empty()) {
                                std::vector<vela_archive::ZipEntry> entries;
                                std::string err;
                                if (vela_archive::zipParse(bytes, entries, err)) {
                                    for (auto& e : entries) {
                                        if (e.isDir()) continue;
                                        std::string want, got;
                                        if (!vela_archive::zipEntryData(bytes, e, want, err))
                                            continue;
                                        if (!readFile("packages/" + name + "/" + e.name, got))
                                            problem(name + " installed file missing: packages/" +
                                                    name + "/" + e.name);
                                        else if (got != want)
                                            problem(name + " installed file modified: packages/" +
                                                    name + "/" + e.name +
                                                    " (differs from the published artifact)");
                                    }
                                }
                            }
                        }
                    }
                }
                // This project's manifest: every dependency must be
                // installed (packages/<name>) and, for local paths,
                // the source must still exist (S2).
                for (const auto& dep : manifestDeps()) {
                    checked++;
                    if (!validPkgName(dep.first)) {
                        problem("bad package name '" + dep.first + "' in vela.toml");
                        continue;
                    }
                    struct stat st {};
                    if (::stat(("packages/" + dep.first).c_str(), &st) != 0)
                        problem(dep.first + " is in vela.toml [dependencies] but "
                                "packages/" + dep.first + " is not installed "
                                "(vela pkg add " + dep.first + " " + dep.second + ")");
                    if (!isConstraint(dep.second) &&
                        dep.second.find("://") == std::string::npos &&
                        dep.second.rfind("git@", 0) != 0 &&
                        ::stat(dep.second.c_str(), &st) != 0)
                        problem(dep.first + " local dependency path no longer "
                                "exists: " + dep.second);
                }
                if (problems) {
                    std::cout << "audit: " << problems << " problem(s) across "
                              << checked << " checked entr" << (checked == 1 ? "y" : "ies") << "\n";
                    return 1;
                }
                std::cout << "audit: ok (" << checked << " entr"
                          << (checked == 1 ? "y" : "ies") << " checked)\n";
                return 0;
            }
            if (sub == "search") {
                auto entries = registryEntries();
                if (entries.empty()) {
                    if (!registryError.empty())
                        std::cerr << registryError << "\n";
                    else
                        std::cerr << "error: no registry index found — set VELA_REGISTRY "
                                     "to a folder holding index.txt or an https:// "
                                     "registry address (see SPEC)\n";
                    return 1;
                }
                std::string term = argc >= 4 ? argv[3] : "";
                for (auto& e : entries)
                    if (term.empty() || e.name.find(term) != std::string::npos)
                        std::cout << e.name << " " << e.version << "  " << e.source << "\n";
                return 0;
            }
            if (sub == "init") {
                std::string name = argc >= 4 ? argv[3] : "my-vela-project";
                if (!validPkgName(name)) return badName(name);
                if (isRegularFile("vela.toml")) { std::cerr << "error: vela.toml already exists\n"; return 1; }
                std::ofstream out("vela.toml");
                out << "[package]\nname = \"" << name << "\"\nversion = \"0.1.0\"\n\n[dependencies]\n";
                std::cout << "created vela.toml for " << name << "\n";
                return 0;
            }
            if (sub == "add") {
                // vela pkg add <git-url|https://...zip> [name]
                // vela pkg add <name> <local-path>
                if (argc < 4) {
                    std::cerr << "error: vela pkg add <git-url> [name]\n"
                                 "       vela pkg add <name> <local-path>\n";
                    return 1;
                }
                std::string first = argv[3];
                bool looksLikeUrl =
                    first.rfind("http://", 0) == 0 ||
                    first.rfind("https://", 0) == 0 ||
                    first.rfind("git@", 0) == 0 ||
                    first.rfind("file://", 0) == 0 ||
                    (first.size() > 4 &&
                     first.substr(first.size() - 4) == ".git");

                bool registryForm = !looksLikeUrl &&
                    first.find('@') != std::string::npos && argc < 5;
                if (registryForm) {
                    auto entries = registryEntries();
                    if (entries.empty()) {
                        if (!registryError.empty())
                            std::cerr << registryError << "\n";
                        else
                            std::cerr << "error: no registry index found — set VELA_REGISTRY "
                                         "to a folder holding index.txt or an https:// "
                                         "registry address (see SPEC)\n";
                        return 1;
                    }
                    // Solve: collect constraints per name, pick the
                    // highest version satisfying all, repeat until the
                    // dependency closure is stable or conflicts.
                    std::map<std::string, std::vector<std::string>> wants;
                    std::string badDep;
                    auto addWant = [&](const std::string& spec) {
                        size_t at = spec.rfind('@');
                        std::string n = at == std::string::npos ? spec : spec.substr(0, at);
                        std::string c = at == std::string::npos ? "*" : spec.substr(at + 1);
                        if (!validPkgName(n)) { badDep = n; return; }
                        wants[n].push_back(c);
                    };
                    addWant(first);
                    if (!badDep.empty()) return badName(badDep);
                    std::map<std::string, RegEntry> chosen;
                    for (int round = 0; round < 64; round++) {
                        bool changed = false;
                        for (auto& kv : wants) {
                            const RegEntry* best = nullptr;
                            for (auto& e : entries) {
                                if (e.name != kv.first) continue;
                                bool ok = true;
                                for (auto& c : kv.second)
                                    if (!satisfies(e.version, c)) ok = false;
                                if (ok && (!best || verCmp(e.version, best->version) > 0))
                                    best = &e;
                            }
                            if (!best) {
                                std::cerr << "error: no version of " << kv.first
                                          << " satisfies";
                                for (auto& c : kv.second) std::cerr << " " << c;
                                std::cerr << " in the registry index\n";
                                return 1;
                            }
                            if (!chosen.count(kv.first) ||
                                chosen[kv.first].version != best->version) {
                                chosen[kv.first] = *best;
                                changed = true;
                                if (!best->deps.empty() && best->deps != "-") {
                                    std::istringstream din(best->deps);
                                    std::string dep;
                                    while (std::getline(din, dep, ','))
                                        if (!dep.empty()) addWant(dep);
                                    if (!badDep.empty()) return badName(badDep);
                                }
                            }
                        }
                        if (!changed) break;
                    }
                    runCmd("mkdir -p packages");
                    for (auto& kv : chosen) {
                        if (!validPkgName(kv.first)) return badName(kv.first);
                        if (insecureSource(kv.second.source)) {
                            std::cerr << "error: registry source for "
                                      << kv.first << " uses plain http:// — "
                                         "refusing; use https:// or git@\n";
                            return 1;
                        }
                        if (kv.second.source.find("::") != std::string::npos ||
                            (!kv.second.source.empty() &&
                             kv.second.source[0] == '-')) {
                            std::cerr << "error: registry source for "
                                      << kv.first << " uses a transport "
                                         "Vela refuses\n";
                            return 1;
                        }
                        bool hostedEntry =
                            kv.second.dir.find("://") != std::string::npos;
                        if (hostedEntry &&
                            !(kv.second.source.size() > 4 &&
                              kv.second.source.substr(
                                  kv.second.source.size() - 4) == ".zip")) {
                            std::cerr << "error: hosted registry entry for "
                                      << kv.first << " is not a .zip "
                                         "artifact — refusing to fetch "
                                      << kv.second.source << "\n";
                            return 1;
                        }
                        if (hostedEntry && kv.second.hash.empty()) {
                            std::cerr << "error: hosted registry entry for "
                                      << kv.first << " " << kv.second.version
                                      << " has no sha256 in the index — "
                                         "refusing to install unverified bytes\n";
                            return 1;
                        }
                        std::string dest = "packages/" + kv.first;
                        struct stat st2;
                        if (::stat(dest.c_str(), &st2) == 0) {
                            lockAppend(kv.first, lockEncode(kv.second.source),
                                       kv.second.hash.empty()
                                           ? kv.second.version : kv.second.hash);
                            std::cout << kv.first << " " << kv.second.version
                                      << " already in packages/\n";
                            continue;
                        }
                        std::string src = kv.second.source;
                        int rc;
                        if (src.size() > 4 && src.substr(src.size() - 4) == ".zip" &&
                            (src.find("://") == std::string::npos ||
                             src.rfind("https://", 0) == 0 ||
                             src.rfind("http://", 0) == 0)) {
                            // Published artifact: verify the recorded
                            // hash, then extract with the traversal-
                            // safe archive reader (no unzip/tar). The
                            // hash check runs before dest is created,
                            // so a corrupted download installs nothing.
                            std::string bytes;
                            if (src.rfind("https://", 0) == 0 ||
                                src.rfind("http://", 0) == 0) {
                                std::string err;
                                int status = 0;
                                if (!hostedRequest("GET", src, "", false,
                                                   {}, bytes, status, err)) {
                                    std::cerr << "error: downloading "
                                              << src << " failed: " << err
                                              << "\n";
                                    return 1;
                                }
                                if (status != 200) {
                                    std::cerr << "error: registry answered "
                                                 "status " << status
                                              << " for " << src << "\n";
                                    return 1;
                                }
                            } else if (!readFile(src, bytes)) {
                                std::cerr << "error: artifact missing: " << src << "\n";
                                return 1;
                            }
                            if (!kv.second.hash.empty() &&
                                "sha256:" + vela_sha::hex(vela_sha::digest(bytes)) != kv.second.hash) {
                                std::cerr << "error: " << kv.first << " " << kv.second.version
                                          << " hash mismatch — refusing to install\n";
                                return 1;
                            }
                            std::vector<vela_archive::ZipEntry> entries;
                            std::string zerr;
                            if (!vela_archive::zipParse(bytes, entries, zerr)) {
                                std::cerr << "error: unsafe/corrupt artifact for " << kv.first
                                          << ": " << zerr << "\n";
                                return 1;
                            }
                            runCmd("mkdir -p " + shellQuote(dest));
                            rc = 0;
                            for (auto& e : entries) {
                                if (e.isDir()) {
                                    runCmd("mkdir -p " + shellQuote(dest + "/" + e.name));
                                    continue;
                                }
                                std::string data;
                                if (!vela_archive::zipEntryData(bytes, e, data, zerr)) { rc = 1; break; }
                                std::string parent = dest + "/" + e.name;
                                size_t slash = parent.find_last_of('/');
                                if (slash != std::string::npos)
                                    runCmd("mkdir -p " + shellQuote(parent.substr(0, slash)));
                                std::ofstream out(dest + "/" + e.name, std::ios::binary);
                                out << data;
                                if (!out) { rc = 1; break; }
                            }
                            if (rc != 0) {
                                std::error_code ec2;
                                std::filesystem::remove_all(dest, ec2);
                                std::cerr << "error: extracting " << kv.first << " failed: " << zerr << "\n";
                                return 1;
                            }
                            lockAppend(kv.first, lockEncode(src), kv.second.hash.empty()
                                       ? kv.second.version : kv.second.hash);
                            std::cout << "fetched " << kv.first << " " << kv.second.version
                                      << " into " << dest << "\n";
                            continue;
                        }
                        if (src.rfind("http://", 0) == 0 ||
                            src.rfind("https://", 0) == 0 ||
                            src.rfind("git@", 0) == 0 ||
                            (src.size() > 4 && src.substr(src.size() - 4) == ".git"))
                            rc = runCmd("git clone --depth 1 -- " + shellQuote(src) +
                                        " " + shellQuote(dest));
                        else
                            rc = runCmd("cp -r " + shellQuote(src) + " " + shellQuote(dest));
                        if (rc != 0) {
                            std::error_code ec;
                            std::filesystem::remove_all(dest, ec);
                            std::cerr << "error: fetching " << kv.first
                                      << " from " << src << " failed\n";
                            return 1;
                        }
                        lockAppend(kv.first, lockEncode(src), kv.second.version);
                        std::cout << "fetched " << kv.first << " "
                                  << kv.second.version << " into " << dest << "\n";
                    }
                    // The direct dependency lands in vela.toml too, so
                    // a fresh clone can reproduce this install (S2).
                    {
                        size_t at = first.rfind('@');
                        std::string depName = at == std::string::npos
                            ? first : first.substr(0, at);
                        std::string constraint = at == std::string::npos
                            ? "*" : first.substr(at + 1);
                        if (validPkgName(depName))
                            setManifestDep(depName, constraint);
                    }
                    return 0;
                }
                if (!looksLikeUrl) {
                    if (argc < 5) {
                        std::cerr << "error: vela pkg add <name> <local-path> "
                                     "(or give a git/https address)\n";
                        return 1;
                    }
                    std::string name = argv[3];
                    std::string src = argv[4];
                    if (!validPkgName(name)) return badName(name);
                    if (src.find_first_of("\"\n\r") != std::string::npos) {
                        std::cerr << "error: dependency path must not contain "
                                     "quotes or line breaks\n";
                        return 1;
                    }
                    struct stat st;
                    if (::stat(src.c_str(), &st) != 0) {
                        std::cerr << "error: dependency path does not exist: "
                                  << src << "\n";
                        return 1;
                    }
                    // Install like every other form (S2): copy into
                    // packages/<name>, record the dependency in
                    // vela.toml and the exact tree in vela.lock, so
                    // import/remove/update/audit all see it.
                    std::string err;
                    if (!installLocal(name, src, err)) {
                        std::cerr << "error: " << err << "\n";
                        return 1;
                    }
                    setManifestDep(name, src);
                    lockAppend(name, lockEncode(src),
                               treeHash("packages/" + name));
                    std::cout << "added " << name << " = " << src
                              << " (installed in packages/" << name << ")\n"
                              << "use it: import \"" << name << "\" as "
                              << name << ";\n";
                    return 0;
                }
                if (insecureSource(first)) {
                    std::cerr << "error: plain http:// package sources are "
                                 "refused — use https:// or git@ so the "
                                 "download cannot be tampered with\n";
                    return 1;
                }
                {
                    // Only transports that fetch code: https, ssh
                    // (git@ / ssh://), an explicit file://, or a local
                    // path. git's ext::/fd:: transports run arbitrary
                    // commands and are never a package source.
                    bool okScheme =
                        first.rfind("https://", 0) == 0 ||
                        (first.rfind("http://", 0) == 0 &&
                         isLoopbackUrl(first)) ||
                        first.rfind("git@", 0) == 0 ||
                        first.rfind("ssh://", 0) == 0 ||
                        first.rfind("file://", 0) == 0 ||
                        (first.find("::") == std::string::npos &&
                            first.find("://") == std::string::npos);
                    if (!okScheme) {
                        std::cerr << "error: package source '" << first
                                  << "' uses a transport Vela refuses — "
                                     "use https://, git@, ssh:// or file://\n";
                        return 1;
                    }
                }
                if (!first.empty() && first[0] == '-') {
                    std::cerr << "error: package source must not start with '-'\n";
                    return 1;
                }
                std::string name = argc >= 5 ? argv[4] : "";
                if (name.empty()) {
                    std::string base = first;
                    while (!base.empty() && base.back() == '/') base.pop_back();
                    size_t slash = base.find_last_of("/:");
                    if (slash != std::string::npos) base = base.substr(slash + 1);
                    for (const char* suffix : {".git", ".tar.gz", ".tgz", ".zip"})
                        if (base.size() > std::strlen(suffix) &&
                            base.substr(base.size() - std::strlen(suffix)) == suffix)
                            base = base.substr(0, base.size() - std::strlen(suffix));
                    name = base;
                }
                if (!validPkgName(name)) return badName(name);
                std::string dest = "packages/" + name;
                struct stat st;
                if (::stat(dest.c_str(), &st) == 0) {
                    std::cerr << "error: " << dest << " already exists — "
                                 "vela pkg remove " << name << " first, or "
                                 "vela pkg update " << name << "\n";
                    return 1;
                }
                runCmd("mkdir -p packages");
                auto endsWith = [](const std::string& x, const char* suf) {
                    size_t n = std::strlen(suf);
                    return x.size() > n && x.compare(x.size() - n, n, suf) == 0;
                };
                bool isArchive = endsWith(first, ".zip") ||
                                 endsWith(first, ".tar.gz") ||
                                 endsWith(first, ".tgz");
                std::string revision = "-";
                if (isArchive) {
                    std::string archive = "packages/" + name + ".download";
                    // https only over the network (http only for
                    // loopback); an explicit file:// archive the user
                    // named themselves is local already.
                    bool loopbackHttp =
                        first.rfind("http://", 0) == 0 && isLoopbackUrl(first);
                    std::string fetch = std::string("curl -fL --proto '") +
                        (first.rfind("file://", 0) == 0 ? "=https,file"
                         : loopbackHttp ? "=http" : "=https") +
                        "' --proto-redir '" +
                        (loopbackHttp ? "=http" : "=https") +
                        "' --output " +
                                        shellQuote(archive) + " " +
                                        shellQuote(first);
                    if (runCmd(fetch) != 0) {
                        std::remove(archive.c_str());
                        std::cerr << "error: downloading " << first
                                  << " failed (needs curl and network)\n";
                        return 1;
                    }
                    runCmd("mkdir -p " + shellQuote(dest));
                    std::string unpack = first.size() > 4 &&
                            first.substr(first.size() - 4) == ".zip"
                        ? "unzip -q -o " + shellQuote(archive) + " -d " + shellQuote(dest)
                        : "tar -xzf " + shellQuote(archive) + " -C " + shellQuote(dest);
                    if (runCmd(unpack) != 0) {
                        // No half-installed package, no leftover download.
                        std::error_code ec;
                        std::filesystem::remove_all(dest, ec);
                        std::remove(archive.c_str());
                        std::cerr << "error: unpacking " << first
                                  << " failed (needs unzip/tar)\n";
                        return 1;
                    }
                    {
                        // Strip symlinks the archive planted: a package
                        // must not point outside its own folder.
                        std::error_code ec;
                        for (auto it = std::filesystem::recursive_directory_iterator(
                                 dest, std::filesystem::directory_options::skip_permission_denied, ec);
                             !ec && it != std::filesystem::recursive_directory_iterator();
                             it.increment(ec)) {
                            if (it->is_symlink(ec)) {
                                std::filesystem::remove(it->path(), ec);
                                ec.clear();
                            }
                        }
                    }
                    // Record the archive fingerprint in vela.lock so a
                    // later reinstall can be checked against it.
                    std::string bytes;
                    if (readFile(archive, bytes))
                        revision = "sha256:" +
                            vela_sha::hex(vela_sha::digest(bytes));
                    std::remove(archive.c_str());
                } else {
                    std::string clone = "git clone --depth 1 -- " +
                                        shellQuote(first) + " " + shellQuote(dest);
                    if (runCmd(clone) != 0) {
                        std::error_code ec;
                        std::filesystem::remove_all(dest, ec);
                        std::cerr << "error: git clone of " << first
                                  << " failed (needs git and network)\n";
                        return 1;
                    }
                    std::string revFile = dest + "/.vela-revision";
                    runCmd("git -C " + shellQuote(dest) +
                           " rev-parse HEAD > " + shellQuote(revFile) + " 2>/dev/null");
                    std::string rev;
                    if (readFile(revFile, rev)) {
                        size_t nl = rev.find('\n');
                        revision = rev.substr(0, nl);
                    }
                    std::remove(revFile.c_str());
                }
                lockAppend(name, lockEncode(first), revision);
                setManifestDep(name, first);
                std::cout << "fetched " << name << " into " << dest
                          << " (recorded in vela.lock)\n"
                          << "use it: import \"packages/" << name
                          << "/<file>.vel\" as " << name << ";\n";
                return 0;
            }
            if (sub == "remove") {
                if (argc < 4) { std::cerr << "error: vela pkg remove <name>\n"; return 1; }
                std::string name = argv[3];
                if (!validPkgName(name)) return badName(name);
                std::string dest = "packages/" + name;
                struct stat st;
                bool installed = ::lstat(dest.c_str(), &st) == 0;
                bool inManifest = manifestDeps().count(name) > 0;
                if (!installed && !inManifest) {
                    std::cerr << "error: no package at " << dest
                              << " and no dependency '" << name
                              << "' in vela.toml\n";
                    return 1;
                }
                if (installed) {
                    std::error_code ec;
                    std::filesystem::remove_all(dest, ec);
                    if (ec || ::lstat(dest.c_str(), &st) == 0) {
                        std::cerr << "error: could not remove " << dest << "\n";
                        return 1;
                    }
                }
                removeManifestDep(name);
                removeLockEntry(name);
                std::cout << "removed " << name << "\n";
                return 0;
            }
            if (sub == "update") {
                std::string only = argc >= 4 ? argv[3] : "";
                // Entries come from vela.lock, plus any local-path
                // dependency that only exists in vela.toml (legacy
                // manifests from before local installs were copied).
                struct Entry { std::string name, source, revision; };
                std::vector<Entry> entries;
                std::set<std::string> seen;
                std::string lock;
                if (readFile("vela.lock", lock)) {
                    std::istringstream in(lock);
                    std::string line;
                    while (std::getline(in, line)) {
                        std::istringstream parts(line);
                        Entry e;
                        if (!(parts >> e.name >> e.source >> e.revision)) continue;
                        e.source = lockDecode(e.source);
                        entries.push_back(e);
                        seen.insert(e.name);
                    }
                }
                for (const auto& dep : manifestDeps()) {
                    if (seen.count(dep.first)) continue;
                    if (isConstraint(dep.second)) continue;
                    entries.push_back({dep.first, dep.second, ""});
                }
                if (entries.empty()) {
                    std::cerr << "error: nothing to update — no entries in "
                                 "vela.lock and no local dependencies in vela.toml\n";
                    return 1;
                }
                int updated = 0, failed = 0;
                for (const auto& e : entries) {
                    if (!only.empty() && only != e.name) continue;
                    if (!validPkgName(e.name)) {
                        std::cerr << "error: bad package name '" << e.name
                                  << "' in vela.lock — refusing\n";
                        failed++;
                        continue;
                    }
                    std::string dest = "packages/" + e.name;
                    struct stat st;
                    bool localSource =
                        e.source.find("://") == std::string::npos &&
                        e.source.rfind("git@", 0) != 0 &&
                        !(e.source.size() > 4 &&
                          e.source.substr(e.source.size() - 4) == ".zip") &&
                        ::stat(e.source.c_str(), &st) == 0;
                    if (localSource) {
                        // Refresh the installed copy from the local
                        // source and re-record its tree hash (S2).
                        std::string err;
                        if (!installLocal(e.name, e.source, err)) {
                            std::cerr << "error: updating " << e.name
                                      << " failed: " << err << "\n";
                            failed++;
                            continue;
                        }
                        setManifestDep(e.name, e.source);
                        lockAppend(e.name, lockEncode(e.source),
                                   treeHash(dest));
                        std::cout << e.name << ": refreshed from "
                                  << e.source << "\n";
                        updated++;
                        continue;
                    }
                    if (::stat((dest + "/.git").c_str(), &st) != 0) {
                        std::cout << e.name << ": not a local or git package, "
                                     "remove and add it again to update\n";
                        continue;
                    }
                    if (runCmd("git -C " + shellQuote(dest) + " pull --ff-only") == 0) {
                        std::string revFile = dest + "/.vela-revision";
                        runCmd("git -C " + shellQuote(dest) +
                               " rev-parse HEAD > " + shellQuote(revFile) + " 2>/dev/null");
                        std::string rev;
                        if (readFile(revFile, rev))
                            lockAppend(e.name, lockEncode(e.source),
                                       rev.substr(0, rev.find('\n')));
                        std::remove(revFile.c_str());
                        updated++;
                    } else {
                        std::cerr << "error: updating " << e.name << " failed\n";
                        failed++;
                    }
                }
                std::cout << updated << " updated, " << failed << " failed\n";
                return failed ? 1 : 0;
            }
            if (sub == "list") {
                // A dependency list, not a dump of vela.toml (S2).
                auto deps = manifestDeps();
                std::vector<std::string> installed;
                std::error_code ec;
                for (auto it = std::filesystem::directory_iterator(
                         "packages", ec);
                     !ec && it != std::filesystem::directory_iterator();
                     it.increment(ec))
                    installed.push_back(it->path().filename().string());
                std::sort(installed.begin(), installed.end());
                std::string lock;
                bool hasLock = readFile("vela.lock", lock) && !lock.empty();
                if (deps.empty() && installed.empty() && !hasLock) {
                    std::cout << "no packages yet — vela pkg add <name> "
                                 "<local-path>, <name>@<constraint>, or "
                                 "<git-url>\n";
                    return 0;
                }
                if (!deps.empty()) {
                    std::cout << "dependencies (vela.toml):\n";
                    for (const auto& dep : deps)
                        std::cout << "  " << dep.first << " = "
                                  << dep.second << "\n";
                }
                if (!installed.empty()) {
                    std::cout << "installed (packages/):\n";
                    for (const auto& name : installed)
                        std::cout << "  " << name << "\n";
                }
                if (hasLock) {
                    std::cout << "fetched (vela.lock):\n";
                    std::istringstream in(lock);
                    std::string line;
                    while (std::getline(in, line))
                        if (!line.empty()) std::cout << "  " << line << "\n";
                }
                return 0;
            }
            std::cerr << "error: vela pkg init [name]\n"
                         "       vela pkg add <git-url|archive-url> [name]\n"
                         "       vela pkg add <name> <local-path>\n"
                         "       vela pkg add <name>@<constraint>  (registry index: VELA_REGISTRY folder or https:// URL)\n"
                         "       vela pkg search [term] | list | update [name] | remove <name>\n"
                         "       vela pkg publish [registry-dir|https://registry] | audit [registry-dir|https://registry]\n";
            return 1;
        }
        if (verb == "check") {
            bool withChecks = false;
            bool strict = false; // --strict: warnings fail too (S8)
            std::vector<std::string> checkFiles;
            for (int i = 2; i < argc; i++) {
                std::string a = argv[i];
                if (a == "--checks") withChecks = true;
                else if (a == "--strict") strict = true;
                else if (a.size() > 1 && a[0] == '-') {
                    std::cerr << "error: unknown option '" << a
                              << "' for vela check (only --checks and --strict)\n"; return 1;
                }
                else checkFiles.push_back(a);
            }
            if (checkFiles.empty()) { std::cerr << "error: vela check needs a file: vela check program.vel [--checks]\n"; return 1; }
            int bad = 0;
            for (const std::string& checkFile : checkFiles) {
                std::string src;
                if (!readFile(checkFile, src)) {
                    std::cerr << "error: cannot open " << checkFile << "\n"; bad++; continue;
                }
                if (src.rfind("#!", 0) == 0) {
                    size_t nl = src.find('\n');
                    src = nl == std::string::npos ? std::string() : "\n" + src.substr(nl + 1);
                }
                if (withChecks) {
                    // check --checks runs the program, then its
                    // check "name" { } blocks (skipped on a normal
                    // run). Exit 1 if any check fails.
                    g_runChecks = true;
                    int rc = runSource(src, false, dirOf(checkFile), "", checkFile);
                    g_runChecks = false;
                    if (rc != 0) bad++;
                    else std::cout << "ok " << checkFile << "\n";
                    continue;
                }
                setSource(src);
                try {
                    Lexer lex(src);
                    Parser parser(lex.scan());
                    auto program = parser.parseProgram();
                    // Diagnostics, by severity (S8): errors fail the
                    // check (exit 1); warnings are printed but exit 0,
                    // unless --strict makes warnings fail too. CI can
                    // tell "broken" from "untidy" by exit code alone.
                    //   errors:   parse errors, non-exhaustive matches,
                    //             undefined variables, := redeclaration
                    //   warnings: unreachable match arms, provably
                    //             broken/always-true contract clauses
                    std::vector<std::pair<int, std::string>> all;
                    for (const auto& w : vela_contracts::checkContracts(program))
                        all.push_back(w);
                    for (const auto& d : parser.checkDiagnostics)
                        all.push_back(d);
                    for (const auto& d : checkNames(program))
                        all.push_back(d);
                    std::sort(all.begin(), all.end());
                    all.erase(std::unique(all.begin(), all.end()), all.end());
                    bool hasError = false, hasWarning = false;
                    for (const auto& d : all) {
                        std::cerr << checkFile << ":" << d.first << ": "
                                  << d.second << "\n";
                        if (d.second.rfind("warning:", 0) == 0) hasWarning = true;
                        else hasError = true;
                    }
                    if (hasError || (strict && hasWarning)) bad++;
                    else std::cout << "ok " << checkFile << "\n";
                } catch (const ParseError& e) {
                    std::cerr << checkFile << ": ";
                    reportError("parse error", e.line, e.what(), e.col);
                    bad++;
                } catch (const std::exception& e) {
                    std::cerr << checkFile << ": error: " << e.what() << "\n"; bad++;
                }
            }
            return bad ? 1 : 0;
        }
        if (verb == "test") {
            if (argc > 3) {
                std::cerr << "error: vela test takes one directory or file, not '"
                          << argv[3] << "'\n"; return 1;
            }
            std::string dir = argc >= 3 ? argv[2] : ".";
            std::vector<std::string> files;
            if (DIR* d = opendir(dir.c_str())) {
                while (auto* e = readdir(d)) {
                    std::string name = e->d_name;
                    bool isTest = (name.size() > 9 && name.substr(name.size() - 9) == "_test.vel") ||
                                  (name.rfind("test_", 0) == 0 && name.size() > 4 &&
                                   name.substr(name.size() - 4) == ".vel");
                    // A plain .vel file with top-level check blocks
                    // is a test file too: its checks live beside the
                    // code. Parsed, not text-searched, so a string or
                    // comment mentioning check "x" does not count.
                    if (!isTest && name.size() > 4 &&
                        name.substr(name.size() - 4) == ".vel") {
                        std::string src;
                        if (readFile(dir + "/" + name, src)) {
                            if (src.rfind("#!", 0) == 0) {
                                size_t nl = src.find('\n');
                                src = nl == std::string::npos ? std::string()
                                                              : "\n" + src.substr(nl + 1);
                            }
                            try {
                                Lexer lex(src);
                                Parser parser(lex.scan());
                                for (const auto& st : parser.parseProgram())
                                    if (dynamic_cast<CheckStmt*>(st.get())) { isTest = true; break; }
                            } catch (...) {}
                        }
                    }
                    if (isTest) files.push_back(dir + "/" + name);
                }
                closedir(d);
            } else if (dir.size() > 4 && dir.substr(dir.size() - 4) == ".vel") {
                files.push_back(dir); // vela test one_file.vel
            } else {
                std::cerr << "error: cannot open directory " << dir << "\n"; return 1;
            }
            std::sort(files.begin(), files.end());
            if (files.empty()) {
                std::cout << "no tests found in " << dir
                          << " (looking for *_test.vel, test_*.vel, and .vel files with check blocks)\n";
                return 1;
            }
            std::string self = argc > 0 && argv[0] ? argv[0] : "vela";
#if defined(__linux__)
            { char buf[4096]; ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf)-1);
              if (n > 0) { buf[n] = '\0'; self = buf; } }
#endif
            int passed = 0, failed = 0;
            for (auto& f : files) {
                pid_t pid = fork();
                if (pid == 0) {
                    // --checks: check "name" { } blocks run too.
                    execl(self.c_str(), self.c_str(), "--checks", f.c_str(), (char*)nullptr);
                    _exit(127);
                }
                int status = 0; waitpid(pid, &status, 0);
                bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
                std::cout << (ok ? "PASS " : "FAIL ") << f << "\n";
                ok ? passed++ : failed++;
            }
            std::cout << passed << " passed, " << failed << " failed, "
                      << files.size() << " total\n";
            return failed ? 1 : 0;
        }
        if (verb == "--checks") {
            if (argc < 3) { std::cerr << "error: vela --checks needs a file: vela --checks program.vel\n"; return 1; }
            g_runChecks = true;
            if (std::string(argv[2]) == "-e") {
                if (argc < 4) { std::cerr << "error: vela --checks -e needs code\n"; return 1; }
                for (int i = 4; i < argc; i++) {
                    if (i == 4 && std::string(argv[i]) == "--") continue;
                    g_programArgs.push_back(argv[i]);
                }
                return runSource(argv[3], false, ".", "", "<command line>");
            }
            std::string src;
            if (!readFile(argv[2], src)) {
                std::cerr << "error: cannot open " << argv[2] << "\n"; return 1;
            }
            for (int i = 3; i < argc; i++) g_programArgs.push_back(argv[i]);
            return runSource(src, false, dirOf(argv[2]), "", argv[2]);
        }
        if (verb == "--profile" && argc >= 4 && std::string(argv[2]) == "-e") {
            g_profile = true;
            for (int i = 4; i < argc; i++) {
                if (i == 4 && std::string(argv[i]) == "--") continue;
                g_programArgs.push_back(argv[i]);
            }
            return runSource(argv[3], false, ".", "", "<command line>");
        }
        if (verb == "-e") {
            if (argc < 3) { std::cerr << "error: vela -e needs code: vela -e \"print(1);\"\n"; return 1; }
            for (int i = 3; i < argc; i++) {
                if (i == 3 && std::string(argv[i]) == "--") continue;
                g_programArgs.push_back(argv[i]);
            }
            return runSource(argv[2], false, ".", "", "<command line>");
        }
        if (verb == "-") {
            for (int i = 2; i < argc; i++) {
                if (i == 2 && std::string(argv[i]) == "--") continue;
                g_programArgs.push_back(argv[i]);
            }
            std::stringstream ss; ss << std::cin.rdbuf();
            return runSource(ss.str(), false, ".", "", "<stdin>");
        }
    }
    std::string path;
    bool dumpTokens = false;

    bool argsOnly = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        // Everything after the program file belongs to the program:
        // `vela prog.vel --help` must reach args(), not the
        // interpreter. Interpreter flags only count before the file
        // (or before `--`, which names the file next).
        if (!path.empty()) {
            g_programArgs.push_back(a);
        } else if (argsOnly) {
            path = a;
        } else if (a == "--") {
            argsOnly = true;
        } else if (a == "--profile") {
            g_profile = true;
        } else if (a == "--vm") {
            g_vmMode = 1;
        } else if (a == "--no-vm") {
            g_vmMode = 0;
        } else if (a == "--vm-stats") {
            g_vmStats = true;
        } else if (a == "--tokens") {
            dumpTokens = true;
        } else if (a == "--version" || a == "-V") {
            std::cout << "Vela 1.10.0\n";
            return 0;
        } else if (a == "--help" || a == "-h") {
            std::cout << "Vela — interpreted programming language\n"
                      << "  vela                 start the REPL\n"
                      << "  vela <file.vel> [args...]  run a Vela program (args() reads the rest)\n"
                      << "  vela check <file.vel>      static diagnostics (undefined names, match exhaustiveness; warnings exit 0, --strict fails them), do not run\n"
                      << "  vela check <file.vel> --checks  run the file and its check blocks\n"
                      << "  vela test [dir|file.vel]   run *_test.vel / test_*.vel / check-block files, checks on\n"
                      << "  vela -e \"code\"             run code from the command line\n"
                      << "  vela -                     run a program read from stdin\n"
                      << "  vela fmt <file.vel> [--check]  format in place (idempotent)\n"
                      << "  vela pkg init|add|search|list|update|remove|publish|audit  packages (vela.toml + vela.lock)\n"
                      << "  vela build app.vel --name MyApp [--icon icon.png]  standalone app\n"
                      << "  vela lsp                   language server for editors (stdio)\n"
                      << "  vela debug <file.vel> --break N  debugger (step/next/locals/stack)\n"
                      << "  --profile                  print per-function calls/seconds after running\n"
                      << "  --vm / --no-vm             bytecode VM on (default) / off (tree-walk only; VELA_VM=0 too)\n"
                      << "  --vm-stats                 print VM compile/fallback counts after running\n"
                      << "  --tokens             dump lexer tokens and exit\n"
                      << "  --version            print version and exit\n"
                      << "  --help               show this help\n";
            return 0;
        } else if (!a.empty() && a[0] != '-') {
            path = a;
        } else {
            std::cerr << "error: unknown option '" << a << "'\n";
            return 1;
        }
    }

    if (path.empty()) {
        if (g_profile || dumpTokens || argsOnly) {
            std::cerr << "error: "
                      << (dumpTokens ? "--tokens" : g_profile ? "--profile" : "--")
                      << " needs a program file: vela "
                      << (dumpTokens ? "--tokens " : g_profile ? "--profile " : "-- ")
                      << "program.vel\n";
            return 1;
        }
        repl(); return 0;
    }
    {
        struct stat pst;
        if (::stat(path.c_str(), &pst) == 0 && S_ISDIR(pst.st_mode)) {
            std::cerr << "error: " << path << " is a folder, not a program file\n";
            return 1;
        }
    }
    std::ifstream in(path);
    if (!in) {
        std::cerr << "error: cannot open " << path << "\n";
        return 1;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    std::string src = ss.str();

    if (dumpTokens) {
        setSource(src);
        try {
            Lexer lex(src);
            auto toks = lex.scan();
            for (const auto& tok : toks) {
                std::cout << tok.line << "\t" << tok.lexeme << "\n";
            }
        } catch (const ParseError& e) {
            reportError("parse error", e.line, e.what(), e.col);
            return 1;
        }
        return 0;
    }

    // base directory for imports
    std::string dir = ".";
    auto slash = path.find_last_of("/\\");
    if (slash != std::string::npos) dir = path.substr(0, slash);

    std::string mainFull = path;
    {
        char* rp = realpath(path.c_str(), nullptr);
        if (rp) { mainFull = rp; free(rp); }
    }
    return runSource(src, false, dir, mainFull, path);
}


// The VM/tree-walk call path uses several KB of native stack per
// Vela frame; at the 2000 call-depth limit that overflowed the
// default 8 MB main-thread stack and segfaulted before the depth
// guard could throw. Run the interpreter on a big-stack thread so
// the guard, not the OS, decides.
int main(int argc, char** argv) {
#if defined(__unix__) || defined(__APPLE__)
    struct Args { int argc; char** argv; int rc; };
    Args args{argc, argv, 1};
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0 &&
        pthread_attr_setstacksize(&attr, 256u << 20) == 0) {
        pthread_t th;
        auto run = [](void* p) -> void* {
            Args* a = static_cast<Args*>(p);
            a->rc = velaMain(a->argc, a->argv);
            return nullptr;
        };
        if (pthread_create(&th, &attr, run, &args) == 0) {
            pthread_join(th, nullptr);
            pthread_attr_destroy(&attr);
            return args.rc;
        }
        pthread_attr_destroy(&attr);
    }
#endif
    return velaMain(argc, argv);
}
