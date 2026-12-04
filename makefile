CMAKE      ?= cmake
CONFIG     ?= release 
BUILD_ROOT ?= build
CMAKE_ARGS ?=
JOBS       ?= $(shell nproc 2>/dev/null || echo 4)

ifndef CMAKE_GENERATOR
  CMAKE_GENERATOR := $(if $(shell command -v ninja 2>/dev/null),Ninja,Unix Makefiles)
endif
BUILD_FILE := $(if $(findstring Ninja,$(CMAKE_GENERATOR)),build.ninja,Makefile)

CONFIGS := release debug asan
release_FLAGS := -DCMAKE_BUILD_TYPE=Release
debug_FLAGS   := -DCMAKE_BUILD_TYPE=Debug
asan_FLAGS    := -DCMAKE_BUILD_TYPE=ASan

.PHONY: all $(CONFIGS) clean help

all: release

$(CONFIGS): %: $(BUILD_ROOT)/%/$(BUILD_FILE)
	@echo "Building $@ configuration..."
	@$(CMAKE) --build $(BUILD_ROOT)/$* --parallel $(JOBS)

$(BUILD_ROOT)/%/$(BUILD_FILE):
	$(CMAKE) -S . -B $(@D) -G '$(CMAKE_GENERATOR)' $($*_FLAGS) $(CMAKE_ARGS)
	@ln -sfn $*/compile_commands.json $(BUILD_ROOT)/compile_commands.json

.PRECIOUS: $(BUILD_ROOT)/%/$(BUILD_FILE)

clean:
	rm -rf $(BUILD_ROOT)

help: 
	@echo "Usage: make [target]"
	@echo "Targets:"
	@echo "  all        - Build the default configuration (Release)"
	@echo "  release    - Build the Release configuration"
	@echo "  debug      - Build the Debug configuration"
	@echo "  asan       - Build the sanitizer configuration (ASan + UBSan)"
	@echo "  clean      - Delete the build directory"
	@echo "  help       - Show this help message"
