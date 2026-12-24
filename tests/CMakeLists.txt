# Hardware-independent kernel sources, compiled with the system compiler and libc
# under ASan and UBSan.
cmake_minimum_required(VERSION 3.25)

project(hypervisor_tests LANGUAGES C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build configuration" FORCE)
endif()

if(NOT CMAKE_C_COMPILER_ID MATCHES "^(GNU|Clang)$")
  message(FATAL_ERROR "Unsupported C compiler '${CMAKE_C_COMPILER_ID}': use GCC or Clang.")
endif()

enable_testing()

set(KERNEL_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../src)

add_compile_options(
  -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function
  -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
)
add_link_options(-fsanitize=address,undefined)

# Usage: add_host_test(<name> <sources>...). src/ is on the include path, so kernel
# headers resolve as in the kernel.
function(add_host_test name)
  add_executable(${name} ${ARGN})
  target_include_directories(${name} PRIVATE ${KERNEL_SRC} ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME ${name} COMMAND ${name})
endfunction()

add_host_test(test_idt test_idt.c ${KERNEL_SRC}/arch/idt.c)
add_host_test(test_cr test_cr.c)
add_host_test(test_frame_alloc test_frame_alloc.c ${KERNEL_SRC}/mm/frame_alloc.c)
add_host_test(test_hhdm test_hhdm.c ${KERNEL_SRC}/mm/hhdm.c)
add_host_test(test_pagetable test_pagetable.c ${KERNEL_SRC}/mm/pagetable.c)
add_host_test(test_mtrr test_mtrr.c ${KERNEL_SRC}/arch/mtrr.c)
add_host_test(test_holes test_holes.c ${KERNEL_SRC}/mm/holes.c)
add_host_test(test_ept test_ept.c ${KERNEL_SRC}/vmx/ept.c ${KERNEL_SRC}/arch/mtrr.c ${KERNEL_SRC}/mm/holes.c ${KERNEL_SRC}/mm/pagetable.c)
add_host_test(test_heap test_heap.c ${KERNEL_SRC}/mm/heap.c)
add_host_test(test_hvlog test_hvlog.c ${KERNEL_SRC}/log/hvlog.c)
add_host_test(test_vmx_caps test_vmx_caps.c ${KERNEL_SRC}/vmx/caps.c)
add_host_test(test_vmx_startup test_vmx_startup.c ${KERNEL_SRC}/vmx/startup.c)
add_host_test(test_vmx_vapic test_vmx_vapic.c ${KERNEL_SRC}/vmx/vapic.c)
add_host_test(test_vmx_insn test_vmx_insn.c ${KERNEL_SRC}/vmx/insn.c)
add_host_test(test_vmx_emulate test_vmx_emulate.c ${KERNEL_SRC}/vmx/emulate.c)
add_host_test(test_vmx_entry_check test_vmx_entry_check.c ${KERNEL_SRC}/vmx/entry_check.c ${KERNEL_SRC}/vmx/caps.c ${KERNEL_SRC}/vmx/emulate.c)
add_host_test(test_acpi_tables test_acpi_tables.c ${KERNEL_SRC}/acpi/tables.c)
add_host_test(test_acpi_madt test_acpi_madt.c ${KERNEL_SRC}/acpi/madt.c ${KERNEL_SRC}/acpi/tables.c)
add_host_test(test_acpi_mcfg test_acpi_mcfg.c ${KERNEL_SRC}/acpi/mcfg.c ${KERNEL_SRC}/acpi/tables.c)
add_host_test(test_acpi_fadt test_acpi_fadt.c ${KERNEL_SRC}/acpi/fadt.c ${KERNEL_SRC}/acpi/tables.c)
add_host_test(test_acpi_dmar test_acpi_dmar.c ${KERNEL_SRC}/acpi/dmar.c ${KERNEL_SRC}/acpi/tables.c)
add_host_test(test_vtd_remap test_vtd_remap.c ${KERNEL_SRC}/vtd/remap.c ${KERNEL_SRC}/mm/holes.c ${KERNEL_SRC}/mm/pagetable.c)
add_host_test(test_acpi_build test_acpi_build.c ${KERNEL_SRC}/acpi/build.c ${KERNEL_SRC}/acpi/fadt.c ${KERNEL_SRC}/acpi/madt.c ${KERNEL_SRC}/acpi/mcfg.c ${KERNEL_SRC}/acpi/tables.c)
add_host_test(test_barrier test_barrier.c)
add_host_test(test_guest1_policy test_guest1_policy.c ${KERNEL_SRC}/guest/guest1_policy.c)
add_host_test(test_guest_linux_boot test_guest_linux_boot.c ${KERNEL_SRC}/guest/linux_boot.c)
add_host_test(test_guest_uart test_guest_uart.c ${KERNEL_SRC}/guest/uart.c)
add_host_test(test_guest_irq test_guest_irq.c ${KERNEL_SRC}/guest/irq.c ${KERNEL_SRC}/vmx/vapic.c)
add_host_test(test_guest_ioapic test_guest_ioapic.c ${KERNEL_SRC}/guest/ioapic.c)
add_host_test(test_pci_msi test_pci_msi.c ${KERNEL_SRC}/pci/msi.c)
# These log, and the real serial.h does port I/O.
foreach(name test_guest_ioapic test_pci_msi)
  target_include_directories(${name} BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs)
endforeach()
