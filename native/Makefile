CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Inative/core/include -Icore/include
LDFLAGS ?= -ldl -lpthread

BUILD_DIR ?= build
CORE_SRCS := \
	core/src/sha256.cpp \
	core/src/pe_clr.cpp \
	core/src/cil_decoder.cpp \
	core/src/codegen_arm64.cpp \
	core/src/codegen_arm32.cpp \
	core/src/translator.cpp \
	core/src/disasm.cpp \
	core/src/elf_emitter.cpp \
	core/src/hook_engine.cpp \
	core/src/il2cpp_bridge.cpp \
	core/src/melon_runtime.cpp

CORE_HDRS := $(wildcard core/include/dartloader/*.hpp)
CORE_OBJS := $(patsubst core/src/%.cpp,$(BUILD_DIR)/%.o,$(CORE_SRCS))

.PHONY: all clean test

all: $(BUILD_DIR)/dartloader-cli

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: core/src/%.cpp $(CORE_HDRS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/dartloader-cli: $(CORE_OBJS) cli/main.cpp
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) cli/main.cpp -o $@ $(LDFLAGS)

$(BUILD_DIR)/dartloader-tests: $(CORE_OBJS) ../tests/test_core.cpp
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) ../tests/test_core.cpp -o $@ $(LDFLAGS)

test: $(BUILD_DIR)/dartloader-cli $(BUILD_DIR)/dartloader-tests
	cd .. && ./native/$(BUILD_DIR)/dartloader-tests

clean:
	rm -rf $(BUILD_DIR)
