# Type-1 Hypervisor

ELF microkernel, no VMX code reached yet.

EDK2 UEFI bootloader code not included yet, probably will create a separate repo.

## TODO
- [ ] IDT for #DF and, consequentially, triple fault handling
- [ ] GOP framebuffer console (optional)
- [ ] Memory pipeline (phys mem alloc, virt mem, kernel heap, etc.)
- [ ] CPUID feature detection (for `VMX`)
- [ ] ACPI
- [ ] VMX module (`CR4.VMXE`, `VMXON`, `VMEXIT`, etc.)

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
