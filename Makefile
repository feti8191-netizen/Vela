CXX ?= g++
CXXFLAGS ?= -std=c++17 -O3 -Wall -Wextra -pedantic -pthread
TARGET = vela
# Separate translation units: vela.cpp (entry/CLI) plus one src/*.cpp
# per logical module, sharing declarations through src/vela.hpp.
# Objects land in build/ with compiler-generated header dependencies
# (-MMD), so `make -j` builds units in parallel and touching one
# module recompiles only the units that include it.
SOURCES = vela.cpp $(sort $(wildcard src/*.cpp))
OBJECTS = $(patsubst %.cpp,build/%.o,$(SOURCES))
DEPS = $(OBJECTS:.o=.d)

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) -o $(TARGET) $(OBJECTS)

build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

-include $(DEPS)

# QA-04: one command runs the regression gate from a clean build:
# audit suite, std behaviour, scenario programs, CLI tool tests,
# and a formatter check over the project's own sources.
test: $(TARGET)
	./vela audit-tests/audit_suite.vel
	./vela audit-tests/std_all.vel
	./vela audit-tests/scenarios_core.vel
	./vela audit-tests/scenarios_text.vel
	./vela audit-tests/strings_unicode_regression.vel
	./vela --no-vm audit-tests/strings_unicode_regression.vel
	./vela audit-tests/scenarios_collections.vel
	./vela audit-tests/scenarios_math.vel
	./vela audit-tests/scenarios_system.vel
	./vela audit-tests/scenarios_ai.vel
	./vela audit-tests/scenarios_grand.vel
	./vela audit-tests/scenarios_keep.vel
	./vela audit-tests/scenarios_round3.vel
	./vela audit-tests/scenarios_round4.vel
	./vela audit-tests/scenarios_bytes_ffi.vel
	./vela audit-tests/scenarios_round5.vel
	./vela audit-tests/scenarios_net.vel
	./vela audit-tests/scenarios_round6_a.vel
	./vela audit-tests/scenarios_round6_b.vel
	./vela audit-tests/scenarios_round6_c.vel
	./vela audit-tests/scenarios_round6_d.vel
	./vela audit-tests/scenarios_round6_e.vel
	./vela audit-tests/scenarios_round5_e.vel
	./vela audit-tests/scenarios_registry_docs_coverage.vel
	./vela audit-tests/scenarios_round7_d.vel
	./vela audit-tests/scenarios_round7_e.vel
	./vela audit-tests/scenarios_round8_b.vel
	./vela --no-vm audit-tests/scenarios_round8_b.vel
	sh audit-tests/tools_test.sh
	sh audit-tests/vm_test.sh
	python3 audit-tests/docs_check.py
	python3 audit-tests/spec_examples_test.py
	python3 audit-tests/error_report_test.py
	./vela fmt --check std/*.vel examples/*.vel projects/*/*.vel


# Sanitizer build: its own object directory, so it never mixes with
# the optimized objects above.
ASAN_CXXFLAGS = -std=c++17 -O1 -g -Wall -Wextra -pedantic -pthread -fsanitize=address,undefined
ASAN_OBJECTS = $(patsubst %.cpp,build-asan/%.o,$(SOURCES))

asan: vela-asan

vela-asan: $(ASAN_OBJECTS)
	$(CXX) $(ASAN_CXXFLAGS) -o vela-asan $(ASAN_OBJECTS)

build-asan/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(ASAN_CXXFLAGS) -MMD -MP -c $< -o $@

-include $(ASAN_OBJECTS:.o=.d)

clean:
	rm -f $(TARGET) vela-asan vela.exe
	rm -rf build build-asan

# Windows build (ROADMAP item 11). The supported spelling is
# mingw-w64: cross-compile from Linux/macOS with the triplet
# compiler, or build natively in an MSYS2 mingw64 shell with
# `make windows WINDOWS_CXX=g++` (that is what CI does — see
# .github/workflows/ci.yml). Guarded shims live in
# src/platform.hpp (Winsock startup, LoadLibrary, path spelling,
# honest fork/wait refusal) and src/ffi.hpp (LoadLibraryA borrow).
# -D_WIN32_WINNT=0x0601 sets the Windows 7 floor the socket code
# assumes (inet_pton); -static keeps vela.exe runnable without
# mingw runtime DLLs beside it; ws2_32 is Winsock. There is no
# `windows-test` target: `make test` drives POSIX shell scripts,
# so Windows CI runs a smoke pass (--version + examples) and says
# so, instead of claiming the full gate ran there.
WINDOWS_CXX ?= x86_64-w64-mingw32-g++
WINDOWS_CXXFLAGS ?= -std=c++17 -O3 -Wall -Wextra -pedantic -pthread
WINDOWS_TARGET = vela.exe

windows: $(WINDOWS_TARGET)

$(WINDOWS_TARGET): $(SOURCES) $(wildcard src/*.hpp)
	$(WINDOWS_CXX) $(WINDOWS_CXXFLAGS) -D_WIN32_WINNT=0x0601 -static -static-libgcc -static-libstdc++ -o $(WINDOWS_TARGET) $(SOURCES) -lws2_32

.PHONY: all test asan clean windows
