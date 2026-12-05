# Type-1 Hypervisor

Higher-half ELF microkernel, no VMX code reached yet.

EDK2 UEFI bootloader code not included, probably will create a separate repo.

<img width="620" height="500" alt="architecture" src="https://github.com/user-attachments/assets/9ae7ee4c-cb8e-4174-9b25-e546bfc0e36a" />

## Requirements
- x86_64 Intel CPU with VT-x, including EPT, unrestricted guest and VPID (AMD-V/SVM not supported yet).
- Intel VT-d IOMMU with interrupt remapping (required for device passthrough).
- UEFI firmware with VT-x and VT-d enabled; CSM disabled so GPUs initialize via GOP.
- One GPU per guest that needs a display (e.g. iGPU + dGPU, with the iGPU kept enabled in firmware).

## TODO
- [ ] IDT for #DF and, consequentially, triple fault handling
- [ ] GOP framebuffer console (optional)
- [ ] Memory pipeline (phys mem alloc, virt mem, kernel heap, etc.)
- [ ] CPUID feature detection (for `VMX`)
- [ ] ACPI
- [ ] VMX module (`CR4.VMXE`, `VMXON`, `VMEXIT`, etc.)
- [ ] UART

## Building
Requires CMake 3.21+, Ninja, NASM and either GCC (GNU ld) or Clang (LLD).

```
make                  # Release build (-O2 -DNDEBUG)
make debug            # Debug build   (-O0 -g3 -fno-omit-frame-pointer)
make asan             # Address Sanitization + Undefined Behavior Sanitization (ASan + UBSan)
make clean            # Deletes the build directory
make help             # Prits help message
```

The kernel is written to `build/<preset>/kernel.elf` (with `compile_commands.json` next to it).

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
    -cpu max \
    -machine q35 \
    -drive if=pflash,format=raw,readonly=on,file=OVMF_CODE.fd \
    -drive if=pflash,format=raw,file=OVMF_VARS.fd \
    -drive file=fat:rw:esp,format=raw \
    -serial stdio \
    -no-reboot -no-shutdown \
    -d int,guest_errors -D qemu.log \
    -s -S
```

## References
- [OSDev](https://wiki.osdev.org/)
