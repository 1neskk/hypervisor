cmake_minimum_required(VERSION 3.25)

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_ASM_NASM_OBJECT_FORMAT elf64)

project(hypervisor LANGUAGES C ASM_NASM)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if (NOT DEFINED CMAKE_COLOR_DIAGNOSTICS)
  set(CMAKE_COLOR_DIAGNOSTICS ON)
endif()

if(NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$")
  message(FATAL_ERROR "Unsupported C compiler '${CMAKE_C_COMPILER_ID}': use GCC or Clang.")
endif()

set(KERNEL_CONFIGS Debug Release ASan)

get_property(multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(multi_config)
  set(CMAKE_CONFIGURATION_TYPES ${KERNEL_CONFIGS} CACHE STRING "" FORCE)
else()
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build configuration" FORCE)
  endif()
  set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS ${KERNEL_CONFIGS})
  if(NOT CMAKE_BUILD_TYPE IN_LIST KERNEL_CONFIGS)
    message(FATAL_ERROR "Unknown CMAKE_BUILD_TYPE '${CMAKE_BUILD_TYPE}'; expected one of: ${KERNEL_CONFIGS}")
  endif()
endif()

# These replace CMake's defaults (e.g. -O3 for Release).
set(CMAKE_C_FLAGS_DEBUG          "-O0 -g3 -fno-omit-frame-pointer")
set(CMAKE_C_FLAGS_RELEASE        "-O2 -DNDEBUG")
set(CMAKE_C_FLAGS_ASAN           "-O1 -g3 -fno-omit-frame-pointer")
set(CMAKE_ASM_NASM_FLAGS_DEBUG   "-g -F dwarf")
set(CMAKE_ASM_NASM_FLAGS_RELEASE "")
set(CMAKE_ASM_NASM_FLAGS_ASAN    "-g -F dwarf")

set(LOG_READER "07:00.0" CACHE STRING "PCI address of the card that reads the log ring over DMA, or empty for none")
if("${LOG_READER}" STREQUAL "")
  set(log_reader_source 0) # 00:00.0 is the host bridge, so 0 can mean none
elseif(LOG_READER MATCHES "^([0-9a-fA-F][0-9a-fA-F]):([01][0-9a-fA-F])\\.([0-7])$")
  math(EXPR log_reader_source "0x${CMAKE_MATCH_1} << 8 | 0x${CMAKE_MATCH_2} << 3 | ${CMAKE_MATCH_3}"
    OUTPUT_FORMAT HEXADECIMAL)
else()
  message(FATAL_ERROR "LOG_READER is '${LOG_READER}'; expected a PCI address such as 07:00.0, or nothing.")
endif()

set(LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/link.ld)

add_executable(kernel
  src/main.c
  src/console.c
  src/kernel.c
  src/mem.c
  src/panic.c
  src/log/hvlog.c
  src/acpi/acpi.c
  src/acpi/build.c
  src/acpi/dmar.c
  src/acpi/fadt.c
  src/acpi/madt.c
  src/acpi/mcfg.c
  src/acpi/tables.c
  src/mm/hhdm.c
  src/mm/holes.c
  src/mm/frame_alloc.c
  src/mm/pmm.c
  src/mm/pagetable.c
  src/mm/heap.c
  src/mm/device.c
  src/arch/apic.c
  src/arch/clock.c
  src/arch/ioapic.c
  src/arch/idt.c
  src/arch/exception.c
  src/arch/exception_entry.asm
  src/arch/percpu.c
  src/arch/reset.c
  src/arch/wrmsr_checked.asm
  src/X64/global_descriptor_table.asm
  src/X64/long_mode.asm
  src/arch/mtrr.c
  src/guest/guest1.c
  src/guest/guest1_policy.c
  src/guest/hpet.c
  src/guest/hypercall.c
  src/guest/interrupt.c
  src/guest/ioapic.c
  src/guest/irq.c
  src/guest/linux_boot.c
  src/guest/mmio.c
  src/guest/ports.c
  src/guest/state.c
  src/guest/switch.c
  src/guest/trap.c
  src/guest/uart.c
  src/guest/vcpu.c
  src/guest/watch.c
  src/vmx/caps.c
  src/vmx/emulate.c
  src/vmx/entry_check.c
  src/vmx/ept.c
  src/vmx/exit.c
  src/vmx/exit_entry.asm
  src/vmx/insn.c
  src/vmx/startup.c
  src/vmx/vapic.c
  src/vmx/vmm.c
  src/pci/config.c
  src/pci/filter.c
  src/pci/msi.c
  src/vtd/remap.c
  src/vtd/vtd.c
)

set_target_properties(kernel PROPERTIES
  SUFFIX ".elf"
  LINK_DEPENDS ${LINKER_SCRIPT}
)

target_include_directories(kernel PRIVATE src)

target_compile_options(kernel PRIVATE
  $<$<COMPILE_LANGUAGE:C>:
    -ffreestanding -fno-stack-protector -fno-pie -fno-pic
    -mno-red-zone -mcmodel=kernel -mgeneral-regs-only
    -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function
  >
)

target_link_options(kernel PRIVATE
  -nostdlib -static -T ${LINKER_SCRIPT}
  -Wl,--build-id=none # link.ld discards .note*
  $<$<C_COMPILER_ID:GNU>:-no-pie>
  $<$<C_COMPILER_ID:Clang>:-fuse-ld=lld>
)

set(is_asan $<CONFIG:ASan>)
set(is_asan_c $<AND:${is_asan},$<COMPILE_LANGUAGE:C>>)

target_sources(kernel PRIVATE
  $<${is_asan}:src/sanitizers/kasan.c>
  $<${is_asan}:src/sanitizers/ubsan.c>
)

target_compile_options(kernel PRIVATE
  $<${is_asan_c}:
    -fsanitize=kernel-address,undefined
    -fno-sanitize-address-use-after-scope
  >
  $<$<AND:${is_asan_c},$<C_COMPILER_ID:GNU>>:
    --param=asan-instrumentation-with-call-threshold=0
    --param=asan-stack=0
    --param=asan-globals=1
  >
  $<$<AND:${is_asan_c},$<C_COMPILER_ID:Clang>>:
    "SHELL:-mllvm -asan-instrumentation-with-call-threshold=0"
    "SHELL:-mllvm -asan-stack=0"
    "SHELL:-mllvm -asan-globals=1"
    # Indirect-call checks read the 8 bytes before the callee, which can fault
    # in front of the first function of the image or asm entry points.
    -fno-sanitize=function
  >
)

set_source_files_properties(src/vtd/vtd.c src/pci/filter.c PROPERTIES
  COMPILE_DEFINITIONS LOG_READER_SOURCE=${log_reader_source}
)

set_source_files_properties(src/sanitizers/kasan.c src/sanitizers/ubsan.c src/log/hvlog.c
  PROPERTIES COMPILE_OPTIONS -fno-sanitize=all
)
