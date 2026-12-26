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
	sh audit-tests/tools_test.sh
	sh audit-tests/vm_test.sh
	python3 audit-tests/docs_check.py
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
	rm -f $(TARGET) vela-asan
	rm -rf build build-asan

# Windows cross-compile (needs mingw-w64; POSIX process/socket shims
# are the remaining porting work — see ROADMAP item 11).
windows: $(SOURCES) $(wildcard src/*.hpp)
	x86_64-w64-mingw32-g++ -std=c++17 -O3 -Wall -Wextra -static -o vela.exe $(SOURCES) -lws2_32

.PHONY: all test asan clean windows
