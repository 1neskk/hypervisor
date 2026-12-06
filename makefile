CMAKE      ?= cmake
CTEST      ?= ctest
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

# Change this to your EDK2 clone path if you want to build the UEFI loader
EDK2_DIR         ?= $(HOME)/sources/edk2-workspace/edk2
LOADER_TARGET    ?= DEBUG
LOADER_TOOLCHAIN ?= GCC
LOADER_WS        := $(abspath $(BUILD_ROOT))/loader
LOADER_EFI       := $(LOADER_WS)/Build/HvBootPkg/$(LOADER_TARGET)_$(LOADER_TOOLCHAIN)/X64/HvBoot.efi

.PHONY: all $(CONFIGS) test loader clean help

all: release

$(CONFIGS): %: $(BUILD_ROOT)/%/$(BUILD_FILE)
	@echo "Building $@ configuration..."
	@$(CMAKE) --build $(BUILD_ROOT)/$* --parallel $(JOBS)

$(BUILD_ROOT)/%/$(BUILD_FILE):
	$(CMAKE) -S . -B $(@D) -G '$(CMAKE_GENERATOR)' $($*_FLAGS) $(CMAKE_ARGS)
	@ln -sfn $*/compile_commands.json $(BUILD_ROOT)/compile_commands.json

.PRECIOUS: $(BUILD_ROOT)/%/$(BUILD_FILE)

test: $(BUILD_ROOT)/test/$(BUILD_FILE)
	@echo "Building and running host tests..."
	@$(CMAKE) --build $(BUILD_ROOT)/test --parallel $(JOBS)
	@$(CTEST) --test-dir $(BUILD_ROOT)/test --output-on-failure

$(BUILD_ROOT)/test/$(BUILD_FILE):
	$(CMAKE) -S tests -B $(@D) -G '$(CMAKE_GENERATOR)' $(CMAKE_ARGS)

loader: SHELL := /bin/bash
loader:
	@test -f '$(EDK2_DIR)/edksetup.sh' || { echo "EDK2 not found at '$(EDK2_DIR)'; set EDK2_DIR" >&2; exit 1; }
	@echo "Building loader ($(LOADER_TARGET)_$(LOADER_TOOLCHAIN))..."
	@mkdir -p '$(LOADER_WS)/Conf'
	@export WORKSPACE='$(LOADER_WS)' CONF_PATH='$(LOADER_WS)/Conf' \
	        EDK_TOOLS_PATH='$(EDK2_DIR)/BaseTools' \
	        PACKAGES_PATH='$(CURDIR)/loader:$(EDK2_DIR)' && \
	    . '$(EDK2_DIR)/edksetup.sh' > /dev/null && \
	    build -p HvBootPkg/HvBootPkg.dsc -a X64 -b $(LOADER_TARGET) -t $(LOADER_TOOLCHAIN) -n $(JOBS) -s
	@cp '$(LOADER_EFI)' '$(LOADER_WS)/hvboot.efi'
	@echo "Loader written to $(LOADER_WS)/hvboot.efi"

clean:
	rm -rf $(BUILD_ROOT)

help: 
	@echo "Usage: make [target]"
	@echo "Targets:"
	@echo "  all        - Build the default configuration (Release)"
	@echo "  release    - Build the Release configuration"
	@echo "  debug      - Build the Debug configuration"
	@echo "  asan       - Build the sanitizer configuration (ASan + UBSan)"
	@echo "  test       - Build and run the host unit tests (ASan + UBSan)"
	@echo "  loader     - Build the UEFI loader (hvboot.efi) with EDK2 at EDK2_DIR"
	@echo "  clean      - Delete the build directory"
	@echo "  help       - Show this help message"
