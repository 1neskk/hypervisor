#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "HvBoot.h"

//
// Extra descriptors reserved on top of the current map size: the boot data
// allocations below, and whatever runs before ExitBootServices(), split a
// few more regions.
//
#define MEMORY_MAP_SLACK  32

/**
  Returns a pool copy of the current memory map.
**/
STATIC EFI_STATUS GetMemoryMapCopy(
    OUT EFI_MEMORY_DESCRIPTOR  **Map,
    OUT UINTN                  *MapSize,
    OUT UINTN                  *DescriptorSize
)
{
    EFI_STATUS  Status;
    UINTN       Size;
    UINTN       MapKey;
    UINT32      DescriptorVersion;

    *Map = NULL;
    Size = 0;

    for ( ; ; ) {
        Status = gBS->GetMemoryMap (&Size, *Map, &MapKey, DescriptorSize, &DescriptorVersion);
        if (Status != EFI_BUFFER_TOO_SMALL) {
            break;
        }

        if (*Map != NULL) {
            FreePool (*Map);
        }

        // Room for the pool allocation itself splitting a region.
        Size += 4 * sizeof (EFI_MEMORY_DESCRIPTOR);
        *Map = AllocatePool (Size);
        if (*Map == NULL) {
            return EFI_OUT_OF_RESOURCES;
        }
    }

    if (EFI_ERROR (Status)) {
        if (*Map != NULL) {
            FreePool (*Map);
            *Map = NULL;
        }

        return Status;
    }

    *MapSize = Size;
    return EFI_SUCCESS;
}

/**
  Computes the end of the physical range the identity and HHDM maps cover:
  the highest memory map address or framebuffer end, rounded up to 1 GiB.
**/
EFI_STATUS GetMaxPhysicalAddress(
    IN  CONST BOOT_FRAMEBUFFER  *Framebuffer,
    OUT UINT64                  *MaxPhys
)
{
    EFI_STATUS             Status;
    EFI_MEMORY_DESCRIPTOR  *Map;
    EFI_MEMORY_DESCRIPTOR  *Descriptor;
    UINTN                  MapSize;
    UINTN                  DescriptorSize;
    UINTN                  Offset;
    UINT64                 Max;

    Status = GetMemoryMapCopy (&Map, &MapSize, &DescriptorSize);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Max = 0;
    for (Offset = 0; Offset < MapSize; Offset += DescriptorSize) {
        Descriptor = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
        Max = MAX (Max, Descriptor->PhysicalStart + EFI_PAGES_TO_SIZE ((UINTN)Descriptor->NumberOfPages));
    }

    FreePool (Map);

    if (Framebuffer->Base != 0) {
        Max = MAX (Max, Framebuffer->Base + Framebuffer->Size);
    }

    Max = ALIGN_VALUE (Max, SIZE_1GB);
    if (Max > MAX_PHYS_LIMIT) {
        DEBUG ((DEBUG_ERROR, "[-] Physical address space ends at %Lx, above the HHDM limit.\n", Max));
        return EFI_UNSUPPORTED;
    }

    *MaxPhys = Max;
    return EFI_SUCCESS;
}

/**
  Reserves the VMM's memory pool: VMM_POOL_SIZE bytes, physically
  contiguous, anywhere in RAM.  The kernel's frame allocator manages it.
**/
EFI_STATUS VmmPoolAllocate(
    OUT EFI_PHYSICAL_ADDRESS  *VmmPool
)
{
    EFI_STATUS  Status;

    Status = gBS->AllocatePages (AllocateAnyPages, HVBOOT_MEM_VMM_POOL, EFI_SIZE_TO_PAGES (VMM_POOL_SIZE), VmmPool);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    DEBUG ((DEBUG_INFO, "[+] VMM pool at %Lx, %Lu MiB.\n", *VmmPool, (UINT64)VMM_POOL_SIZE / SIZE_1MB));
    return EFI_SUCCESS;
}

/**
  Allocates everything the handoff writes after ExitBootServices(): the
  BOOT_INFO and its memory-map array (one HVBOOT_MEM_BOOT_DATA block), the
  kernel stack, and a buffer for the final UEFI memory map.

  Nothing may be allocated between this call and ExitAndJump().
**/
EFI_STATUS HandoffAllocate(
    OUT HANDOFF  *Handoff
)
{
    EFI_STATUS             Status;
    EFI_MEMORY_DESCRIPTOR  *Map;
    UINTN                  MapSize;
    UINTN                  DescriptorSize;
    UINTN                  BootDataSize;
    EFI_PHYSICAL_ADDRESS   BootData;
    EFI_PHYSICAL_ADDRESS   Stack;

    ZeroMem (Handoff, sizeof (*Handoff));

    Status = GetMemoryMapCopy (&Map, &MapSize, &DescriptorSize);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    FreePool (Map);

    Handoff->EfiMapCapacity = MapSize + MEMORY_MAP_SLACK * DescriptorSize;
    Handoff->RegionCapacity = Handoff->EfiMapCapacity / DescriptorSize;

    Handoff->EfiMap = AllocatePool (Handoff->EfiMapCapacity);
    if (Handoff->EfiMap == NULL) {
        return EFI_OUT_OF_RESOURCES;
    }

    BootDataSize = sizeof (BOOT_INFO) + Handoff->RegionCapacity * sizeof (BOOT_MEMORY_REGION);
    Status = gBS->AllocatePages (AllocateAnyPages, HVBOOT_MEM_BOOT_DATA, EFI_SIZE_TO_PAGES (BootDataSize), &BootData);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Status = gBS->AllocatePages (AllocateAnyPages, HVBOOT_MEM_BOOT_DATA, EFI_SIZE_TO_PAGES (KERNEL_STACK_SIZE), &Stack);
    if (EFI_ERROR (Status)) {
        return Status;
    }

    Handoff->BootInfo = (BOOT_INFO *)(UINTN)BootData;
    Handoff->Regions = (BOOT_MEMORY_REGION *)(Handoff->BootInfo + 1);
    Handoff->StackTop = Stack + KERNEL_STACK_SIZE;

    ZeroMem (Handoff->BootInfo, BootDataSize);

    DEBUG ((
        DEBUG_INFO,
        "[+] BootInfo at %p, stack top %Lx, room for %u map entries.\n",
        Handoff->BootInfo,
        Handoff->StackTop,
        (UINT32)Handoff->RegionCapacity
    ));

    return EFI_SUCCESS;
}

STATIC UINT32 TranslateMemoryType(
    IN UINT32  Type
)
{
    switch (Type) {
        case EfiConventionalMemory:
        case EfiBootServicesCode:
        case EfiBootServicesData:
            return BootMemUsable;

        case EfiLoaderCode:
        case EfiLoaderData:
            return BootMemBootloaderReclaimable;

        case EfiACPIReclaimMemory:
            return BootMemAcpiReclaim;

        case EfiACPIMemoryNVS:
            return BootMemAcpiNvs;

        case EfiMemoryMappedIO:
        case EfiMemoryMappedIOPortSpace:
            return BootMemMmio;

        case EfiRuntimeServicesCode:
        case EfiRuntimeServicesData:
            return BootMemRuntimeServices;

        case HVBOOT_MEM_KERNEL:
            return BootMemKernel;

        case HVBOOT_MEM_PAGE_TABLES:
            return BootMemPageTables;

        case HVBOOT_MEM_BOOT_DATA:
            return BootMemBootData;

        case HVBOOT_MEM_VMM_POOL:
            return BootMemVmmPool;

        default:
            return BootMemReserved;
    }
}

/**
  Converts the UEFI memory map into BOOT_MEMORY_REGIONs, merging adjacent
  regions of the same type.  Runs after ExitBootServices(), so it must not
  call any boot service.

  @return The number of regions written.
**/
STATIC UINTN TranslateMemoryMap(
    IN  CONST EFI_MEMORY_DESCRIPTOR  *Map,
    IN  UINTN                        MapSize,
    IN  UINTN                        DescriptorSize,
    OUT BOOT_MEMORY_REGION           *Regions,
    IN  UINTN                        Capacity
)
{
    CONST EFI_MEMORY_DESCRIPTOR  *Descriptor;
    UINTN                        Offset;
    UINTN                        Count;
    UINT64                       Base;
    UINT64                       Length;
    UINT32                       Type;

    Count = 0;

    // Step by DescriptorSize: it may be larger than sizeof (EFI_MEMORY_DESCRIPTOR).
    for (Offset = 0; Offset + DescriptorSize <= MapSize; Offset += DescriptorSize) {
        Descriptor = (CONST EFI_MEMORY_DESCRIPTOR *)((CONST UINT8 *)Map + Offset);
        Base = Descriptor->PhysicalStart;
        Length = EFI_PAGES_TO_SIZE ((UINTN)Descriptor->NumberOfPages);
        Type = TranslateMemoryType (Descriptor->Type);

        if (Length == 0) {
            continue;
        }

        if (Count > 0 && Regions[Count - 1].Type == Type &&
            Regions[Count - 1].Base + Regions[Count - 1].Length == Base) {
            Regions[Count - 1].Length += Length;
            continue;
        }

        if (Count == Capacity) {
            break;
        }

        Regions[Count].Base = Base;
        Regions[Count].Length = Length;
        Regions[Count].Type = Type;
        Regions[Count].Reserved = 0;
        Count++;
    }

    return Count;
}

/**
  Exits boot services, fills in BOOT_INFO and jumps to the kernel.

  @return Only returns if ExitBootServices() failed.
**/
EFI_STATUS ExitAndJump(
    IN EFI_HANDLE              ImageHandle,
    IN HANDOFF                 *Handoff,
    IN CONST LOADED_KERNEL     *Kernel,
    IN UINT64                  *Pml4,
    IN CONST BOOT_FRAMEBUFFER  *Framebuffer,
    IN UINT64                  AcpiRsdp,
    IN EFI_PHYSICAL_ADDRESS    VmmPool
)
{
    EFI_STATUS  Status;
    UINTN       Attempt;
    UINTN       MapSize;
    UINTN       MapKey;
    UINTN       DescriptorSize;
    UINT32      DescriptorVersion;
    BOOT_INFO   *BootInfo;

    DEBUG ((DEBUG_INFO, "[+] Exiting boot services.\n"));

    //
    // ExitBootServices() fails with EFI_INVALID_PARAMETER if the map changed
    // since GetMemoryMap(); after a failure only these two calls are allowed.
    //
    Status = EFI_INVALID_PARAMETER;
    for (Attempt = 0; Attempt < 3 && EFI_ERROR (Status); Attempt++) {
        MapSize = Handoff->EfiMapCapacity;
        Status = gBS->GetMemoryMap (&MapSize, Handoff->EfiMap, &MapKey, &DescriptorSize, &DescriptorVersion);
        if (EFI_ERROR (Status)) {
            return Status;
        }

        Status = gBS->ExitBootServices (ImageHandle, MapKey);
    }

    if (EFI_ERROR (Status)) {
        return Status;
    }

    //
    // Boot services are gone: no gBS, no ConOut, no allocations from here on.
    // DEBUG() still works because it drives COM1 directly.
    //
    BootInfo = Handoff->BootInfo;

    BootInfo->Magic = BOOT_INFO_MAGIC;
    BootInfo->Version = BOOT_INFO_VERSION;
    BootInfo->Size = sizeof (BOOT_INFO);
    BootInfo->HhdmOffset = HHDM_BASE;
    BootInfo->KernelPhysBase = Kernel->PhysBase;
    BootInfo->KernelVirtBase = Kernel->VirtBase;
    BootInfo->KernelSize = Kernel->Size;
    BootInfo->MemoryMap = (UINT64)(UINTN)Handoff->Regions;
    BootInfo->MemoryMapCount = TranslateMemoryMap (
                                   Handoff->EfiMap,
                                   MapSize,
                                   DescriptorSize,
                                   Handoff->Regions,
                                   Handoff->RegionCapacity
                               );
    CopyMem (&BootInfo->Framebuffer, Framebuffer, sizeof (BOOT_FRAMEBUFFER));
    BootInfo->AcpiRsdp = AcpiRsdp;
    BootInfo->VmmPoolPhys = VmmPool;
    BootInfo->VmmPoolSize = VMM_POOL_SIZE;

    DEBUG ((
        DEBUG_INFO,
        "[+] %Lu memory regions, jumping to %Lx.\n",
        BootInfo->MemoryMapCount,
        Kernel->Entry
    ));

    JumpToKernel (
        (UINT64)(UINTN)Pml4,
        Kernel->Entry,
        HHDM_BASE + Handoff->StackTop,
        HHDM_BASE + (UINT64)(UINTN)BootInfo
    );

    // JumpToKernel() never returns.
    CpuDeadLoop ();
    return EFI_ABORTED;
}
