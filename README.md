# Type-1 Hypervisor

Higher-half ELF microkernel, no VMX code reached yet.

## Requirements
- x86_64 Intel CPU with VT-x, including EPT, unrestricted guest and VPID (AMD-V/SVM not supported yet).
- Intel VT-d IOMMU with interrupt remapping (required for device passthrough).
- UEFI firmware with VT-x and VT-d enabled; CSM disabled so GPUs initialize via GOP.
- One GPU per guest that needs a display (e.g. iGPU + dGPU, with the iGPU kept enabled in firmware).

## TODO
- [x] IDT for #DF and, consequentially, triple fault handling
- [ ] GOP framebuffer console (optional)
- [x] Memory pipeline (phys mem alloc, VMM page tables, kernel heap)
- [ ] CPUID feature detection (for `VMX`)
- [ ] ACPI
- [ ] VMX module (`CR4.VMXE`, `VMXON`, `VMEXIT`, etc.)
- [x] UART

## Building
Requires CMake 3.21+, Ninja, NASM and either GCC (GNU ld) or Clang (LLD).

```
make                  # Release build (-O2 -DNDEBUG)
make debug            # Debug build   (-O0 -g3 -fno-omit-frame-pointer)
make asan             # Address Sanitization + Undefined Behavior Sanitization (ASan + UBSan)
make test             # Host unit tests (tests/, system compiler under ASan + UBSan, run by ctest)
make loader           # UEFI loader (EDK2 HvBootPkg)
make clean            # Deletes the build directory
make help             # Prints a help message
```

The kernel is written to `build/<preset>/kernel.elf` (with `compile_commands.json` next to it).

The loader is written to `build/loader/hvboot.efi`. `make loader` needs an EDK2 clone with BaseTools built,
at `EDK2_DIR` (default `~/sources/edk2-workspace/edk2`). `LOADER_TARGET` picks the EDK2 target (default `DEBUG`).
The loader reads `\kernel.elf` from the volume it was started from, so an ESP holding the loader as
`\EFI\BOOT\BOOTX64.EFI` and the kernel as `\kernel.elf` boots straight into the kernel.

The ASan configuration links a small in-kernel runtime (`src/sanitizers/`) that reports over serial:
- **KASAN** shadows only the kernel image (a static 512 KiB shadow covering up to 4 MiB), so it catches
  out-of-bounds accesses to globals, including through `memcpy`/`memset`/`memmove`. The stack, boot info and
  HHDM are not checked yet. It halts on the first report.
- **UBSan** reports each check site once and keeps running, except for `__builtin_unreachable`.

## QEMU
Tested on QEMU with OVMF:
```
qemu-system-x86_64 \
    -m 512M \
    -cpu host \
    -accel kvm \
    -machine q35 \
    -drive if=pflash,format=raw,readonly=on,file=OVMF_CODE.fd \
    -drive if=pflash,format=raw,file=OVMF_VARS.fd \
    -drive file=fat:rw:esp,format=raw \
    -serial stdio \
    -no-reboot -no-shutdown \
    -s -S
```

## References
- [OSDev](https://wiki.osdev.org/)
- [Intel® SDM Vol. 3A](https://www.intel.com/content/dam/www/public/us/en/documents/manuals/64-ia-32-architectures-software-developer-vol-3a-part-1-manual.pdf)
- [PC16550D Universal Asynchronous Receiver/Transmitter With FIFOs](https://media.digikey.com/pdf/Data%20Sheets/Texas%20Instruments%20PDFs/PC16550D.pdf)
