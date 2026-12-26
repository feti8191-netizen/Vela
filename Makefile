CXX ?= g++
CXXFLAGS ?= -std=c++17 -O3 -Wall -Wextra -pedantic -pthread
TARGET = vela
# QA-03: the interpreter lives in logical section modules under src/,
# included by vela.cpp in dependency order (unity build, move-only).
SOURCES = vela.cpp $(wildcard src/*.hpp)

all: $(TARGET)

$(TARGET): $(SOURCES)
	$(CXX) $(CXXFLAGS) -o $(TARGET) vela.cpp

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
	sh audit-tests/tools_test.sh
	sh audit-tests/vm_test.sh
	python3 audit-tests/docs_check.py
	./vela fmt --check std/*.vel examples/*.vel projects/*/*.vel

asan: $(SOURCES)
	$(CXX) -std=c++17 -O1 -g -Wall -Wextra -pedantic -fsanitize=address,undefined -o vela-asan vela.cpp

clean:
	rm -f $(TARGET) vela-asan

# Windows cross-compile (needs mingw-w64; POSIX process/socket shims
# are the remaining porting work — see ROADMAP item 11).
windows: $(SOURCES)
	x86_64-w64-mingw32-g++ -std=c++17 -O3 -Wall -Wextra -static -o vela.exe vela.cpp -lws2_32

.PHONY: all test asan clean windows
