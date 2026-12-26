// ---------------------------------------------------------------------------
// Standalone apps: `vela build app.vel --name MyApp [--icon icon.png]`
// copies this executable and appends a bundle holding the program and
// every file it imports (imports rewritten to bundle keys). Running
// the copy finds the bundle in its own tail and runs the program —
// no Vela install, no std/ folder, works from any folder.
// ---------------------------------------------------------------------------
static std::string readWholeFile(const std::string& path, bool& ok) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { ok = false; return ""; }
    std::stringstream ss; ss << in.rdbuf();
    ok = true;
    return ss.str();
}

// If this executable carries an app bundle, load it and return true.
static bool loadEmbeddedApp(const std::string& exePath) {
    bool ok = false;
    std::string bytes = readWholeFile(exePath, ok);
    if (!ok || bytes.size() < 32) return false;
    const std::string marker = "\nVELA-APP-END ";
    size_t at = bytes.rfind(marker);
    if (at == std::string::npos) return false;
    long long payloadLen = std::atoll(bytes.c_str() + at + marker.size());
    if (payloadLen <= 0 || (size_t)payloadLen > at) return false;
    std::string payload = bytes.substr(at - (size_t)payloadLen, (size_t)payloadLen);
    if (payload.rfind("VELAAPP1\n", 0) != 0) return false;
    size_t pos = 9;
    while (pos < payload.size()) {
        size_t nl = payload.find('\n', pos);
        if (nl == std::string::npos) break;
        std::string header = payload.substr(pos, nl - pos);
        pos = nl + 1;
        if (header.rfind("main ", 0) == 0) {
            g_embeddedMain = header.substr(5);
        } else if (header.rfind("file ", 0) == 0) {
            size_t sp = header.rfind(' ');
            if (sp == std::string::npos) return false;
            std::string key = header.substr(5, sp - 5);
            long long len = std::atoll(header.c_str() + sp + 1);
            if (len < 0 || pos + (size_t)len > payload.size()) return false;
            g_embeddedFiles[key] = payload.substr(pos, (size_t)len);
            pos += (size_t)len;
            if (pos < payload.size() && payload[pos] == '\n') pos++;
        } else {
            return false;
        }
    }
    return !g_embeddedMain.empty() &&
           g_embeddedFiles.count(g_embeddedMain) > 0;
}

static std::vector<std::string> importPathsIn(const std::string& src) {
    std::vector<std::string> out;
    try {
        Lexer lex(stripShebangLine(src));
        auto toks = lex.scan();
        for (size_t i = 0; i < toks.size(); i++) {
            if (toks[i].type != Tok::Import) continue;
            // TOOL-02: scan to the terminating ';' — a selective
            // import can name any number of members before the path.
            for (size_t j = i + 1; j < toks.size(); j++) {
                if (toks[j].type == Tok::String) { out.push_back(toks[j].str); break; }
                if (toks[j].type == Tok::Semi) break;
            }
        }
    } catch (const ParseError&) {
        // The build step reports the parse error itself.
    }
    return out;
}

static int buildApp(int argc, char** argv) {
    // vela build <app.vel> [--name Name] [--icon icon.png] [-o path]
    std::string appPath, name, icon, outPath;
    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--name" && i + 1 < argc) name = argv[++i];
        else if (a == "--icon" && i + 1 < argc) icon = argv[++i];
        else if (a == "-o" && i + 1 < argc) outPath = argv[++i];
        else if (appPath.empty()) appPath = a;
        else {
            std::cerr << "error: unexpected argument '" << a << "'\n";
            return 1;
        }
    }
    if (appPath.empty()) {
        std::cerr << "error: vela build needs a program: "
                     "vela build app.vel --name MyApp [--icon icon.png]\n";
        return 1;
    }
    {
        struct stat ast;
        if (::stat(appPath.c_str(), &ast) == 0 && S_ISDIR(ast.st_mode)) {
            std::cerr << "error: " << appPath << " is a folder, not a program file\n";
            return 1;
        }
    }
    bool ok = false;
    std::string mainSrc = readWholeFile(appPath, ok);
    if (!ok) {
        std::cerr << "error: cannot open " << appPath << "\n";
        return 1;
    }
    if (!name.empty()) {
        // --name names the app (and the default output file); it is
        // not a path. Use -o for a path. Control characters would
        // also break/inject lines into the .desktop file.
        bool badName = name == "." || name == "..";
        for (unsigned char c : name)
            if (c == '/' || c == '\\' || c < 0x20 || c == 0x7f) badName = true;
        if (badName) {
            std::cerr << "error: --name '" << name
                      << "' must be a plain app name (no slashes or "
                         "control characters) — use -o <path> for a path\n";
            return 1;
        }
    }
    if (!icon.empty()) {
        // Validate the icon up front: a missing icon must not leave
        // a half-finished build behind after printing "built".
        bool iconOk = false;
        readWholeFile(icon, iconOk);
        struct stat ist;
        if (!iconOk || (::stat(icon.c_str(), &ist) == 0 && S_ISDIR(ist.st_mode))) {
            std::cerr << "error: cannot open icon " << icon << "\n";
            return 1;
        }
    }
    if (name.empty()) {
        std::string base = appPath;
        size_t slash = base.find_last_of("/\\");
        if (slash != std::string::npos) base = base.substr(slash + 1);
        size_t dot = base.rfind('.');
        if (dot != std::string::npos) base = base.substr(0, dot);
        name = base;
    }
    if (outPath.empty()) outPath = name;
    // Never overwrite the source (or any bundled import, or the vela
    // executable itself): an extensionless script's default output name
    // IS the script, and -o can point anywhere. Compare file identity,
    // not spellings, so links and ./ spellings are caught too.
    auto sameFile = [](const std::string& a, const std::string& b) {
        struct stat sa, sb;
        if (::stat(a.c_str(), &sa) == 0 && ::stat(b.c_str(), &sb) == 0)
            return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
        return canonicalPath(a) == canonicalPath(b);
    };
    if (sameFile(appPath, outPath)) {
        std::cerr << "error: output '" << outPath
                  << "' would overwrite the source '" << appPath
                  << "' — pass -o <other name>\n";
        return 1;
    }
#if defined(_WIN32)
    if (outPath.size() < 4 || outPath.substr(outPath.size() - 4) != ".exe")
        outPath += ".exe";
#endif

    // Collect the program and everything it imports, transitively.
    // Each file gets a bundle key; import lines are rewritten to it.
    std::map<std::string, std::string> bundle;       // key -> source
    std::map<std::string, std::string> keyForFile;   // canonical -> key
    std::vector<std::pair<std::string, std::string>> queue; // file, dir
    auto dirOf = [](const std::string& p) {
        size_t slash = p.find_last_of('/');
        return slash == std::string::npos ? std::string(".")
                                          : p.substr(0, slash);
    };
    std::string mainFull = canonicalPath(appPath);
    keyForFile[mainFull] = "bundle/main.vel";
    queue.push_back({mainFull, dirOf(mainFull)});
    size_t nextKey = 0;
    while (!queue.empty()) {
        auto [file, dir] = queue.back();
        queue.pop_back();
        std::string key = keyForFile[file];
        if (bundle.count(key)) continue;
        bool readOk = false;
        std::string src = readWholeFile(file, readOk);
        if (!readOk) {
            std::cerr << "error: cannot read " << file << "\n";
            return 1;
        }
        // Parse-check every bundled file before shipping it.
        try {
            // TOOL-03: shebang scripts build like they run.
            Lexer lex(stripShebangLine(src));
            Parser parser(lex.scan()); parser.parseProgram();
        } catch (const ParseError& e) {
            std::cerr << "error: " << file << " line " << e.line << ": "
                      << e.what() << "\n";
            return 1;
        }
        for (const std::string& imp : importPathsIn(src)) {
            std::vector<std::string> candidates;
            if (!imp.empty() && imp[0] == '/') candidates.push_back(imp);
            else {
                candidates.push_back(dir + "/" + imp);
                if (imp.rfind("std/", 0) != 0) candidates.push_back(imp);
                // Short std import: import "money" as Money;
                if (imp.find('/') == std::string::npos &&
                    imp.find('.') == std::string::npos) {
                    candidates.push_back(dir + "/std/" + imp + ".vel");
                    candidates.push_back("std/" + imp + ".vel");
                    if (!g_exeDir.empty())
                        candidates.push_back(g_exeDir + "/std/" + imp + ".vel");
                }
                if (const char* vp = std::getenv("VELA_PATH")) {
                    std::string rest = vp;
                    while (!rest.empty()) {
                        size_t colon = rest.find(':');
                        std::string d = rest.substr(0, colon);
                        if (!d.empty()) candidates.push_back(d + "/" + imp);
                        if (colon == std::string::npos) break;
                        rest = rest.substr(colon + 1);
                    }
                }
                if (!g_exeDir.empty()) candidates.push_back(g_exeDir + "/" + imp);
                if (imp.rfind("std/", 0) == 0) candidates.push_back(imp);
                candidates.push_back("packages/" + imp);
            }
            std::string found;
            for (auto& c : candidates)
                if (isRegularFile(c)) { found = canonicalPath(c); break; }
            if (found.empty()) {
                std::cerr << "error: " << file << " imports '" << imp
                          << "' but that file was not found\n";
                return 1;
            }
            if (!keyForFile.count(found)) {
                keyForFile[found] =
                    "bundle/mod" + std::to_string(nextKey++) + ".vel";
                queue.push_back({found, dirOf(found)});
            }
            // Rewrite this import line to the bundle key.
            std::string quoted = "\"" + imp + "\"";
            std::string replacement = "\"" + keyForFile[found] + "\"";
            size_t pos = 0;
            while ((pos = src.find(quoted, pos)) != std::string::npos) {
                size_t lineStart = src.rfind('\n', pos);
                std::string line = src.substr(
                    lineStart == std::string::npos ? 0 : lineStart + 1,
                    pos - (lineStart == std::string::npos ? 0 : lineStart + 1));
                if (line.find("import") != std::string::npos) {
                    src.replace(pos, quoted.size(), replacement);
                    pos += replacement.size();
                } else {
                    pos += quoted.size();
                }
            }
        }
        bundle[key] = src;
    }

    for (auto& kv : keyForFile)
        if (sameFile(kv.first, outPath)) {
            std::cerr << "error: output '" << outPath
                      << "' would overwrite bundled file '" << kv.first
                      << "' — pass -o <other name>\n";
            return 1;
        }
    if (!icon.empty() && sameFile(icon, outPath)) {
        std::cerr << "error: output '" << outPath
                  << "' would overwrite the icon '" << icon
                  << "' — pass -o <other name>\n";
        return 1;
    }

    std::string payload = "VELAAPP1\nmain bundle/main.vel\n";
    for (auto& kv : bundle) {
        payload += "file " + kv.first + " " +
                   std::to_string(kv.second.size()) + "\n";
        payload += kv.second;
        payload += "\n";
    }

    // Copy this executable (minus any bundle it already carries).
    std::string selfPath = argv[0] ? argv[0] : "vela";
#if defined(__linux__)
    { char buf[4096]; ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
      if (n > 0) { buf[n] = '\0'; selfPath = buf; } }
#endif
    bool selfOk = false;
    std::string selfBytes = readWholeFile(selfPath, selfOk);
    if (!selfOk) {
        std::cerr << "error: cannot read the vela executable at " << selfPath << "\n";
        return 1;
    }
    {
        const std::string marker = "\nVELA-APP-END ";
        size_t at = selfBytes.rfind(marker);
        if (at != std::string::npos) {
            long long len = std::atoll(selfBytes.c_str() + at + marker.size());
            if (len > 0 && (size_t)len <= at &&
                selfBytes.compare(at - (size_t)len, 9, "VELAAPP1\n") == 0)
                selfBytes = selfBytes.substr(0, at - (size_t)len);
        }
    }
    if (sameFile(selfPath, outPath)) {
        std::cerr << "error: output '" << outPath
                  << "' would overwrite the vela executable itself"
                     " — pass -o <other name>\n";
        return 1;
    }
    {
        // Write beside the target, then rename over it: an interrupted
        // or failed build never leaves a truncated app (or source).
        std::string tmpPath = outPath + ".vela-build-tmp";
        {
            std::ofstream out(tmpPath, std::ios::binary);
            if (!out) {
                std::cerr << "error: cannot write " << outPath << "\n";
                return 1;
            }
            out << selfBytes << payload
                << "\nVELA-APP-END " << payload.size() << "\n";
            out.flush();
            if (!out) {
                std::cerr << "error: writing " << outPath << " failed\n";
                std::remove(tmpPath.c_str());
                return 1;
            }
        }
#if !defined(_WIN32)
        ::chmod(tmpPath.c_str(), 0755);
#endif
        if (std::rename(tmpPath.c_str(), outPath.c_str()) != 0) {
            std::cerr << "error: cannot move the built app to " << outPath
                      << ": " << std::strerror(errno) << "\n";
            std::remove(tmpPath.c_str());
            return 1;
        }
    }
    std::cout << "built " << outPath << " (" << bundle.size()
              << " Vela files inside, runs without a Vela install)\n";

    if (!icon.empty()) {
        bool iconOk = false;
        std::string iconBytes = readWholeFile(icon, iconOk);
        if (!iconOk) {
            std::cerr << "error: cannot open icon " << icon << "\n";
            return 1;
        }
#if defined(__linux__)
        std::string iconOut = outPath + ".png";
        { std::ofstream o(iconOut, std::ios::binary); o << iconBytes; }
        std::string absOut = canonicalPath(outPath);
        std::string absIcon = canonicalPath(iconOut);
        std::string desktopPath = outPath + ".desktop";
        std::ofstream desk(desktopPath);
        desk << "[Desktop Entry]\nType=Application\nName=" << name
             << "\nExec=" << absOut << "\nIcon=" << absIcon
             << "\nTerminal=false\nCategories=Utility;\n";
        ::chmod(desktopPath.c_str(), 0755);
        std::cout << "icon: " << iconOut << " + " << desktopPath
                  << " (double-click the .desktop file; move both "
                     "together if you move the app)\n";
#elif defined(_WIN32)
        std::cout << "icon note: Windows .exe icons are set with a "
                     "resource editor (e.g. Resource Hacker) or at "
                     "compile time with windres; the app itself is "
                     "ready. See docs.\n";
#else
        std::cout << "icon note: on macOS, wrap the app in a .app "
                     "folder with Contents/Resources and an "
                     "Info.plist naming the icon. See docs.\n";
#endif
    }
#if !defined(_WIN32)
    if (outPath.size() >= 4 && outPath.substr(outPath.size() - 4) == ".exe")
        std::cout << "note: this is a " 
#if defined(__APPLE__)
                  << "macOS"
#else
                  << "Linux"
#endif
                  << " program with an .exe name — it will not run on "
                     "Windows. Build on Windows (or cross-compile "
                     "vela.cpp with mingw-w64) for a real Windows .exe; "
                     "then `vela build` there makes Windows apps.\n";
#endif
    return 0;
}

