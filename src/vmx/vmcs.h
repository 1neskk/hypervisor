#ifndef VMX_VMCS_H
#define VMX_VMCS_H

// VMCS control fields: the bit of each control the VMM reads or sets. The VMX
// capability MSRs (vmx/caps.h) say which of them a CPU lets software set.
// Then the encodings of the VMCS fields the VMM reads or writes.

// Pin-based VM-execution controls (32 bits): asynchronous events.
// SDM Vol. 3C, "Pin-Based VM-Execution Controls".
#define VMX_PIN_EXTERNAL_INTERRUPT_EXITING (1u << 0) // external interrupts cause VM exits instead of going through the guest IDT
#define VMX_PIN_NMI_EXITING                (1u << 3) // NMIs cause VM exits
#define VMX_PIN_VIRTUAL_NMIS               (1u << 5) // NMI blocking in the guest is virtual, and NMI-window exiting works
#define VMX_PIN_PREEMPTION_TIMER           (1u << 6) // the VMX-preemption timer counts down in non-root operation and exits at 0
#define VMX_PIN_POSTED_INTERRUPTS          (1u << 7) // an interrupt with the posted-interrupt notification vector updates the virtual APIC instead of exiting

// Primary processor-based VM-execution controls (32 bits): synchronous events,
// mostly instructions that exit.
// SDM Vol. 3C, "Processor-Based VM-Execution Controls".
#define VMX_PROC_INTERRUPT_WINDOW_EXITING (1u << 2)  // exit as soon as the guest can take an interrupt (RFLAGS.IF = 1, no blocking)
#define VMX_PROC_TSC_OFFSETTING           (1u << 3)  // RDTSC, RDTSCP and IA32_TIME_STAMP_COUNTER reads add the VMCS TSC offset
#define VMX_PROC_HLT_EXITING              (1u << 7)
#define VMX_PROC_INVLPG_EXITING           (1u << 9)
#define VMX_PROC_MWAIT_EXITING            (1u << 10)
#define VMX_PROC_RDPMC_EXITING            (1u << 11)
#define VMX_PROC_RDTSC_EXITING            (1u << 12)
#define VMX_PROC_CR3_LOAD_EXITING         (1u << 15) // MOV to CR3 exits unless the value matches a CR3-target value
#define VMX_PROC_CR3_STORE_EXITING        (1u << 16) // MOV from CR3 exits
#define VMX_PROC_TERTIARY_CONTROLS        (1u << 17) // the tertiary controls are used
#define VMX_PROC_CR8_LOAD_EXITING         (1u << 19)
#define VMX_PROC_CR8_STORE_EXITING        (1u << 20)
#define VMX_PROC_TPR_SHADOW               (1u << 21) // TPR virtualization through the virtual-APIC page; the base of APIC virtualization
#define VMX_PROC_NMI_WINDOW_EXITING       (1u << 22)
#define VMX_PROC_MOV_DR_EXITING           (1u << 23)
#define VMX_PROC_UNCONDITIONAL_IO_EXITING (1u << 24) // every I/O instruction exits; ignored when the I/O bitmaps are used
#define VMX_PROC_IO_BITMAPS               (1u << 25) // the two 4 KiB I/O bitmaps pick which ports exit
#define VMX_PROC_MONITOR_TRAP_FLAG        (1u << 27) // exit after each guest instruction: single-stepping from the VMM
#define VMX_PROC_MSR_BITMAPS              (1u << 28) // the 4 KiB MSR bitmap picks which RDMSR and WRMSR exit; without it, all do
#define VMX_PROC_MONITOR_EXITING          (1u << 29)
#define VMX_PROC_PAUSE_EXITING            (1u << 30)
#define VMX_PROC_SECONDARY_CONTROLS       (1u << 31) // the secondary controls are used

// Secondary processor-based VM-execution controls (32 bits). They apply only
// while VMX_PROC_SECONDARY_CONTROLS is 1.
// SDM Vol. 3C, "Processor-Based VM-Execution Controls".
#define VMX_PROC2_VIRTUALIZE_APIC_ACCESSES  (1u << 0)  // guest accesses to the APIC-access page go to the virtual APIC
#define VMX_PROC2_EPT                       (1u << 1)  // guest-physical addresses go through the EPT
#define VMX_PROC2_DESCRIPTOR_TABLE_EXITING  (1u << 2)  // LGDT, LIDT, LLDT, LTR, SGDT, SIDT, SLDT and STR exit
#define VMX_PROC2_RDTSCP                    (1u << 3)  // without it, RDTSCP raises #UD in the guest
#define VMX_PROC2_VIRTUALIZE_X2APIC         (1u << 4)  // RDMSR and WRMSR to x2APIC MSRs go to the virtual APIC
#define VMX_PROC2_VPID                      (1u << 5)  // TLB entries are tagged with the VMCS's VPID, so VM entries and exits keep them
#define VMX_PROC2_WBINVD_EXITING            (1u << 6)
#define VMX_PROC2_UNRESTRICTED_GUEST        (1u << 7)  // the guest may run in real mode or unpaged protected mode (needs EPT)
#define VMX_PROC2_APIC_REGISTER_VIRT        (1u << 8)  // most APIC register reads and writes complete in the virtual APIC without exiting
#define VMX_PROC2_VIRTUAL_INTERRUPT_DELIVERY (1u << 9) // pending virtual interrupts are delivered, and EOIs completed, without exiting
#define VMX_PROC2_PAUSE_LOOP_EXITING        (1u << 10) // a spin of PAUSEs exits
#define VMX_PROC2_INVPCID                   (1u << 12) // without it, INVPCID raises #UD in the guest
#define VMX_PROC2_VMFUNC                    (1u << 13) // VMFUNC is usable in the guest
#define VMX_PROC2_VMCS_SHADOWING            (1u << 14)
#define VMX_PROC2_PML                       (1u << 17) // page-modification logging
#define VMX_PROC2_EPT_VIOLATION_VE          (1u << 18) // EPT violations may become #VE in the guest
#define VMX_PROC2_XSAVES                    (1u << 20) // without it, XSAVES and XRSTORS raise #UD in the guest
#define VMX_PROC2_MODE_BASED_EPT_EXECUTE    (1u << 22)
#define VMX_PROC2_TSC_SCALING               (1u << 25)
#define VMX_PROC2_USER_WAIT_PAUSE           (1u << 26) // without it, TPAUSE, UMONITOR and UMWAIT raise #UD in the guest

// Tertiary processor-based VM-execution controls (64 bits). They apply only
// while VMX_PROC_TERTIARY_CONTROLS is 1.
// SDM Vol. 3C, "Processor-Based VM-Execution Controls".
#define VMX_PROC3_IPI_VIRTUALIZATION (1ull << 4) // ICR writes that send a fixed IPI post it to the target vCPU without exiting

// Primary VM-exit controls (32 bits).
// SDM Vol. 3C, "VM-Exit Controls".
#define VMX_EXIT_SAVE_DEBUG_CONTROLS     (1u << 2)  // DR7 and IA32_DEBUGCTL are saved to the guest area
#define VMX_EXIT_HOST_ADDRESS_SPACE_SIZE (1u << 9)  // the host runs in 64-bit mode after the exit
#define VMX_EXIT_LOAD_PERF_GLOBAL_CTRL   (1u << 12)
#define VMX_EXIT_ACK_INTERRUPT_ON_EXIT   (1u << 15) // an external-interrupt exit acknowledges the interrupt and stores its vector
#define VMX_EXIT_SAVE_PAT                (1u << 18)
#define VMX_EXIT_LOAD_PAT                (1u << 19)
#define VMX_EXIT_SAVE_EFER               (1u << 20)
#define VMX_EXIT_LOAD_EFER               (1u << 21)
#define VMX_EXIT_SAVE_PREEMPTION_TIMER   (1u << 22) // the timer's remaining count is saved, so it resumes where it stopped
#define VMX_EXIT_LOAD_CET_STATE          (1u << 28)

// VM-entry controls (32 bits).
// SDM Vol. 3C, "VM-Entry Controls".
#define VMX_ENTRY_LOAD_DEBUG_CONTROLS   (1u << 2)
#define VMX_ENTRY_IA32E_MODE_GUEST      (1u << 9)  // the guest enters in IA-32e mode; mirrors guest IA32_EFER.LMA
#define VMX_ENTRY_TO_SMM                (1u << 10)
#define VMX_ENTRY_DEACTIVATE_DUAL_MONITOR (1u << 11)
#define VMX_ENTRY_LOAD_PERF_GLOBAL_CTRL (1u << 13)
#define VMX_ENTRY_LOAD_PAT              (1u << 14)
#define VMX_ENTRY_LOAD_EFER             (1u << 15)
#define VMX_ENTRY_LOAD_CET_STATE        (1u << 20)

// VMCS field encodings, the operand VMREAD and VMWRITE take.
// SDM Vol. 3D, "32-Bit Read-Only Data Fields".
#define VMCS_VM_INSTRUCTION_ERROR 0x00004400u // why the last VMfailValid failed; SDM Vol. 3C, "VM-Instruction Error Numbers"

// The default1 class of each control word: controls the first VMX CPUs fixed to
// 1. On a CPU whose IA32_VMX_BASIC reports the TRUE capability MSRs, some of
// them may be 0, and software that doesn't know a control should leave it at 1.
// SDM Vol. 3D, "Reserved Controls and Default Settings", and the sections on
// each capability MSR that follow it.
#define VMX_PIN_DEFAULT1   0x00000016u // bits 1, 2, 4
#define VMX_PROC_DEFAULT1  0x0401E172u // bits 1, 4-6, 8, 13-16, 26
#define VMX_EXIT_DEFAULT1  0x00036DFFu // bits 0-8, 10, 11, 13, 14, 16, 17
#define VMX_ENTRY_DEFAULT1 0x000011FFu // bits 0-8, 12

// The extended-page-table pointer, VMCS_EPT_POINTER.
// SDM Vol. 3C, "Extended-Page-Table Pointer (EPTP)".
#define VMX_EPTP_MEM_TYPE_UC        0ull
#define VMX_EPTP_MEM_TYPE_WB        6ull
#define VMX_EPTP_MEM_TYPE_MASK      0x7ull
#define VMX_EPTP_WALK_LENGTH_SHIFT  3      // bits 5:3: levels minus 1
#define VMX_EPTP_WALK_LENGTH_MASK   0x38ull
#define VMX_EPTP_ACCESSED_DIRTY     (1ull << 6)
#define VMX_EPTP_RESERVED_LOW_MASK  0xF80ull // bits 11:7 must be 0 (bit 7 is supervisor shadow-stack control, unused)

#endif // VMX_VMCS_H
