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
#define VMX_PROC2_RDRAND_EXITING            (1u << 11)
#define VMX_PROC2_INVPCID                   (1u << 12) // without it, INVPCID raises #UD in the guest
#define VMX_PROC2_VMFUNC                    (1u << 13) // VMFUNC is usable in the guest
#define VMX_PROC2_VMCS_SHADOWING            (1u << 14)
#define VMX_PROC2_PML                       (1u << 17) // page-modification logging
#define VMX_PROC2_EPT_VIOLATION_VE          (1u << 18) // EPT violations may become #VE in the guest
#define VMX_PROC2_CONCEAL_VMX_FROM_PT       (1u << 19)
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

// VMCS field encodings, the operand VMREAD and VMWRITE take. An encoding's
// bits 14:13 give the field's width (16-bit, 64-bit, 32-bit, natural) and bits
// 11:10 its type (control, read-only data, guest state, host state).
// SDM Vol. 3D, "Field Encoding in VMCS".

// 16-bit fields. SDM Vol. 3D, "16-Bit Control Fields", "16-Bit Guest-State
// Fields" and "16-Bit Host-State Fields".
#define VMCS_VPID             0x00000000u
#define VMCS_GUEST_ES_SEL     0x00000800u
#define VMCS_GUEST_CS_SEL     0x00000802u
#define VMCS_GUEST_SS_SEL     0x00000804u
#define VMCS_GUEST_DS_SEL     0x00000806u
#define VMCS_GUEST_FS_SEL     0x00000808u
#define VMCS_GUEST_GS_SEL     0x0000080Au
#define VMCS_GUEST_LDTR_SEL   0x0000080Cu
#define VMCS_GUEST_TR_SEL     0x0000080Eu
#define VMCS_HOST_ES_SEL      0x00000C00u
#define VMCS_HOST_CS_SEL      0x00000C02u
#define VMCS_HOST_SS_SEL      0x00000C04u
#define VMCS_HOST_DS_SEL      0x00000C06u
#define VMCS_HOST_FS_SEL      0x00000C08u
#define VMCS_HOST_GS_SEL      0x00000C0Au
#define VMCS_HOST_TR_SEL      0x00000C0Cu

// 64-bit fields. SDM Vol. 3D, "64-Bit Control Fields", "64-Bit Read-Only Data
// Field", "64-Bit Guest-State Fields" and "64-Bit Host-State Fields".
#define VMCS_IO_BITMAP_A          0x00002000u
#define VMCS_IO_BITMAP_B          0x00002002u
#define VMCS_MSR_BITMAP           0x00002004u
#define VMCS_EXIT_MSR_STORE_ADDR  0x00002006u
#define VMCS_EXIT_MSR_LOAD_ADDR   0x00002008u
#define VMCS_ENTRY_MSR_LOAD_ADDR  0x0000200Au
#define VMCS_TSC_OFFSET           0x00002010u
#define VMCS_VIRTUAL_APIC_ADDR    0x00002012u
#define VMCS_APIC_ACCESS_ADDR     0x00002014u
#define VMCS_EPT_POINTER          0x0000201Au
#define VMCS_XSS_EXITING_BITMAP   0x0000202Cu
#define VMCS_PROC_CONTROLS3       0x00002034u // tertiary processor-based controls
#define VMCS_GUEST_PHYS_ADDR      0x00002400u // the guest-physical address of an EPT violation or misconfiguration
#define VMCS_LINK_POINTER         0x00002800u
#define VMCS_GUEST_DEBUGCTL       0x00002802u
#define VMCS_GUEST_PAT            0x00002804u
#define VMCS_GUEST_EFER           0x00002806u
#define VMCS_GUEST_PERF_GLOBAL_CTRL 0x00002808u
#define VMCS_GUEST_PDPTE0         0x0000280Au
#define VMCS_GUEST_PDPTE1         0x0000280Cu
#define VMCS_GUEST_PDPTE2         0x0000280Eu
#define VMCS_GUEST_PDPTE3         0x00002810u
#define VMCS_HOST_PAT             0x00002C00u
#define VMCS_HOST_EFER            0x00002C02u
#define VMCS_HOST_PERF_GLOBAL_CTRL 0x00002C04u

// 32-bit fields. SDM Vol. 3D, "32-Bit Control Fields", "32-Bit Read-Only Data
// Fields", "32-Bit Guest-State Fields" and "32-Bit Host-State Field".
#define VMCS_PIN_CONTROLS          0x00004000u
#define VMCS_PROC_CONTROLS         0x00004002u // primary processor-based controls
#define VMCS_EXCEPTION_BITMAP      0x00004004u
#define VMCS_PF_ERROR_MASK         0x00004006u
#define VMCS_PF_ERROR_MATCH        0x00004008u
#define VMCS_CR3_TARGET_COUNT      0x0000400Au
#define VMCS_EXIT_CONTROLS         0x0000400Cu
#define VMCS_EXIT_MSR_STORE_COUNT  0x0000400Eu
#define VMCS_EXIT_MSR_LOAD_COUNT   0x00004010u
#define VMCS_ENTRY_CONTROLS        0x00004012u
#define VMCS_ENTRY_MSR_LOAD_COUNT  0x00004014u
#define VMCS_ENTRY_INTR_INFO       0x00004016u // the event VM entry injects, VMX_INTR_INFO_* format
#define VMCS_ENTRY_EXCEPTION_ERROR 0x00004018u
#define VMCS_ENTRY_INSTR_LENGTH    0x0000401Au
#define VMCS_TPR_THRESHOLD         0x0000401Cu
#define VMCS_PROC_CONTROLS2        0x0000401Eu // secondary processor-based controls
#define VMCS_VM_INSTRUCTION_ERROR  0x00004400u // why the last VMfailValid failed, VMX_ERROR_*
#define VMCS_EXIT_REASON           0x00004402u // bits 15:0 the basic reason, VMX_EXIT_*; bit 31 a failed VM entry
#define VMCS_EXIT_INTR_INFO        0x00004404u
#define VMCS_EXIT_INTR_ERROR       0x00004406u
#define VMCS_IDT_VECTORING_INFO    0x00004408u // the event the exit interrupted the delivery of, VMX_INTR_INFO_* format
#define VMCS_IDT_VECTORING_ERROR   0x0000440Au
#define VMCS_EXIT_INSTR_LENGTH     0x0000440Cu
#define VMCS_EXIT_INSTR_INFO       0x0000440Eu
#define VMCS_GUEST_ES_LIMIT        0x00004800u
#define VMCS_GUEST_CS_LIMIT        0x00004802u
#define VMCS_GUEST_SS_LIMIT        0x00004804u
#define VMCS_GUEST_DS_LIMIT        0x00004806u
#define VMCS_GUEST_FS_LIMIT        0x00004808u
#define VMCS_GUEST_GS_LIMIT        0x0000480Au
#define VMCS_GUEST_LDTR_LIMIT      0x0000480Cu
#define VMCS_GUEST_TR_LIMIT        0x0000480Eu
#define VMCS_GUEST_GDTR_LIMIT      0x00004810u
#define VMCS_GUEST_IDTR_LIMIT      0x00004812u
#define VMCS_GUEST_ES_AR           0x00004814u // access rights, VMX_AR_* format
#define VMCS_GUEST_CS_AR           0x00004816u
#define VMCS_GUEST_SS_AR           0x00004818u
#define VMCS_GUEST_DS_AR           0x0000481Au
#define VMCS_GUEST_FS_AR           0x0000481Cu
#define VMCS_GUEST_GS_AR           0x0000481Eu
#define VMCS_GUEST_LDTR_AR         0x00004820u
#define VMCS_GUEST_TR_AR           0x00004822u
#define VMCS_GUEST_INTERRUPTIBILITY 0x00004824u // VMX_INTERRUPTIBILITY_*
#define VMCS_GUEST_ACTIVITY        0x00004826u // VMX_ACTIVITY_*
#define VMCS_GUEST_SMBASE          0x00004828u
#define VMCS_GUEST_SYSENTER_CS     0x0000482Au
#define VMCS_GUEST_PREEMPTION_TIMER 0x0000482Eu
#define VMCS_HOST_SYSENTER_CS      0x00004C00u

// Natural-width fields: 64 bits on a CPU with Intel 64. SDM Vol. 3D,
// "Natural-Width Control Fields", "Natural-Width Read-Only Data Fields",
// "Natural-Width Guest-State Fields" and "Natural-Width Host-State Fields".
#define VMCS_CR0_GUEST_HOST_MASK  0x00006000u // a 1: the VMM owns the CR0 bit; guest reads see the shadow, and a write that changes it exits
#define VMCS_CR4_GUEST_HOST_MASK  0x00006002u
#define VMCS_CR0_READ_SHADOW      0x00006004u
#define VMCS_CR4_READ_SHADOW      0x00006006u
#define VMCS_CR3_TARGET0          0x00006008u
#define VMCS_EXIT_QUALIFICATION   0x00006400u
#define VMCS_GUEST_LINEAR_ADDR    0x0000640Au
#define VMCS_GUEST_CR0            0x00006800u
#define VMCS_GUEST_CR3            0x00006802u
#define VMCS_GUEST_CR4            0x00006804u
#define VMCS_GUEST_ES_BASE        0x00006806u
#define VMCS_GUEST_CS_BASE        0x00006808u
#define VMCS_GUEST_SS_BASE        0x0000680Au
#define VMCS_GUEST_DS_BASE        0x0000680Cu
#define VMCS_GUEST_FS_BASE        0x0000680Eu
#define VMCS_GUEST_GS_BASE        0x00006810u
#define VMCS_GUEST_LDTR_BASE      0x00006812u
#define VMCS_GUEST_TR_BASE        0x00006814u
#define VMCS_GUEST_GDTR_BASE      0x00006816u
#define VMCS_GUEST_IDTR_BASE      0x00006818u
#define VMCS_GUEST_DR7            0x0000681Au
#define VMCS_GUEST_RSP            0x0000681Cu
#define VMCS_GUEST_RIP            0x0000681Eu
#define VMCS_GUEST_RFLAGS         0x00006820u
#define VMCS_GUEST_PENDING_DBG    0x00006822u
#define VMCS_GUEST_SYSENTER_ESP   0x00006824u
#define VMCS_GUEST_SYSENTER_EIP   0x00006826u
#define VMCS_HOST_CR0             0x00006C00u
#define VMCS_HOST_CR3             0x00006C02u
#define VMCS_HOST_CR4             0x00006C04u
#define VMCS_HOST_FS_BASE         0x00006C06u
#define VMCS_HOST_GS_BASE         0x00006C08u
#define VMCS_HOST_TR_BASE         0x00006C0Au
#define VMCS_HOST_GDTR_BASE       0x00006C0Cu
#define VMCS_HOST_IDTR_BASE       0x00006C0Eu
#define VMCS_HOST_SYSENTER_ESP    0x00006C10u
#define VMCS_HOST_SYSENTER_EIP    0x00006C12u
#define VMCS_HOST_RSP             0x00006C14u
#define VMCS_HOST_RIP             0x00006C16u

// The VMCS link pointer when VMCS shadowing is off: VM entry checks that it is
// all ones. SDM Vol. 3C, "Checks on Guest Non-Register State".
#define VMCS_LINK_POINTER_NONE 0xFFFFFFFFFFFFFFFFull

// Segment access rights, as the guest-state area holds them: the descriptor's
// type, S, DPL and P in bits 7:0, then AVL, L, D/B and G in bits 15:12, plus an
// "unusable" bit for a segment register that holds no usable segment, such as
// one loaded with a null selector. SDM Vol. 3C, "Guest Register State".
#define VMX_AR_TYPE_MASK      0x0000000Fu
#define VMX_AR_TYPE_ACCESSED  0x00000001u // in a code or data segment's type
#define VMX_AR_TYPE_WRITABLE  0x00000002u // data: writable; code: readable
#define VMX_AR_TYPE_CONFORMING 0x00000004u // code: conforming; data: expand-down
#define VMX_AR_TYPE_CODE      0x00000008u
#define VMX_AR_S              0x00000010u // 1: code or data; 0: system (LDT, TSS)
#define VMX_AR_DPL_SHIFT      5
#define VMX_AR_DPL_MASK       0x00000060u
#define VMX_AR_P              0x00000080u
#define VMX_AR_AVL            0x00001000u
#define VMX_AR_L              0x00002000u // 64-bit code segment
#define VMX_AR_DB             0x00004000u
#define VMX_AR_G              0x00008000u // limit counts 4 KiB units
#define VMX_AR_UNUSABLE       0x00010000u
#define VMX_AR_RESERVED_MASK  0xFFFE0F00u // bits 11:8 and 31:17 must be 0
#define VMX_AR_DESC_FLAGS_SHIFT 8         // a descriptor's flags nibble, bits 7:4 of its byte 6, lands in bits 15:12

// System-descriptor types in the access rights of LDTR and TR.
// SDM Vol. 3A, "System Descriptor Types".
#define VMX_AR_TYPE_LDT          0x2u
#define VMX_AR_TYPE_TSS16_BUSY   0x3u
#define VMX_AR_TYPE_TSS_BUSY     0xBu // a busy 32-bit TSS, or a busy 64-bit TSS in IA-32e mode

// The access rights every segment register holds in virtual-8086 mode: a
// present, DPL 3, read/write accessed data segment, 000000F3H, with a 64 KiB
// limit and a base of the selector times 16. SDM Vol. 3C, "Checks on Guest
// Segment Registers".
#define VMX_AR_V8086 (VMX_AR_TYPE_WRITABLE | VMX_AR_TYPE_ACCESSED | VMX_AR_S | VMX_AR_DPL_MASK | VMX_AR_P)
#define V8086_SEGMENT_LIMIT 0xFFFFu
#define REAL_MODE_BASE_SHIFT 4

// Guest interruptibility state. SDM Vol. 3C, "Guest Non-Register State".
#define VMX_INTERRUPTIBILITY_STI     (1u << 0) // the instruction before was STI: interrupts wait one instruction
#define VMX_INTERRUPTIBILITY_MOV_SS  (1u << 1) // the instruction before was MOV SS or POP SS
#define VMX_INTERRUPTIBILITY_SMI     (1u << 2)
#define VMX_INTERRUPTIBILITY_NMI     (1u << 3) // the guest is in its NMI handler, until IRET
#define VMX_INTERRUPTIBILITY_ENCLAVE (1u << 4)
#define VMX_INTERRUPTIBILITY_RESERVED_MASK 0xFFFFFFE0u

// Guest pending debug exceptions. SDM Vol. 3C, "Checks on Guest Non-Register
// State".
#define VMX_PENDING_DBG_ENABLED_BP    (1ull << 12) // an enabled breakpoint matched (with B3:B0)
#define VMX_PENDING_DBG_BS            (1ull << 14) // a single-step trap is pending
#define VMX_PENDING_DBG_RTM           (1ull << 16) // a debug exception hit inside an RTM region
#define VMX_PENDING_DBG_RESERVED_MASK 0xFFFFFFFFFFFEAFF0ull // bits 11:4, 13, 15, 63:17

// Guest activity states. SDM Vol. 3C, "Guest Non-Register State".
#define VMX_ACTIVITY_ACTIVE        0u
#define VMX_ACTIVITY_HLT           1u
#define VMX_ACTIVITY_SHUTDOWN      2u
#define VMX_ACTIVITY_WAIT_FOR_SIPI 3u // the vCPU sits after an INIT until a SIPI exits

// Interruption information: the format of the VM-entry interruption field (the
// event VM entry injects), the VM-exit interruption field and the IDT-vectoring
// field. SDM Vol. 3C, "VM-Entry Controls for Event Injection" and "Information
// for VM Exits Due to Vectored Events".
#define VMX_INTR_INFO_VECTOR_MASK  0x000000FFu
#define VMX_INTR_INFO_TYPE_SHIFT   8
#define VMX_INTR_INFO_TYPE_MASK    0x00000700u
#define VMX_INTR_INFO_ERROR_CODE   (1u << 11) // the event pushes an error code
#define VMX_INTR_INFO_NESTED_EXCEPTION (1u << 13)
#define VMX_INTR_INFO_RESERVED_MASK 0x7FFFD000u // bits 30:14 and 12
#define VMX_INTR_INFO_VALID        (1u << 31)
#define VMX_INTR_TYPE_EXTERNAL     0u
#define VMX_INTR_TYPE_RESERVED     1u
#define VMX_INTR_TYPE_NMI          2u
#define VMX_INTR_TYPE_HW_EXCEPTION 3u
#define VMX_INTR_TYPE_SW_INTERRUPT 4u
#define VMX_INTR_TYPE_PRIV_SW_EXCEPTION 5u
#define VMX_INTR_TYPE_SW_EXCEPTION 6u
#define VMX_INTR_ERROR_CODE_RESERVED 0xFFFF0000u // an injected error code has 16 bits
#define X86_MAX_INSTRUCTION_LENGTH 15u
#define VMX_INTR_TYPE_OTHER        7u

// The exit-reason field: bits 15:0 the basic exit reason, then flags.
// SDM Vol. 3C, "Basic VM-Exit Information".
#define VMX_EXIT_REASON_BASIC_MASK  0x0000FFFFu
#define VMX_EXIT_REASON_ENTRY_FAIL  (1u << 31) // VM entry failed after loading part of the guest state

// Basic exit reasons. SDM Vol. 3D, "VMX Basic Exit Reasons".
#define VMX_EXIT_EXCEPTION_NMI       0u
#define VMX_EXIT_EXTERNAL_INTERRUPT  1u
#define VMX_EXIT_TRIPLE_FAULT        2u
#define VMX_EXIT_INIT                3u
#define VMX_EXIT_SIPI                4u
#define VMX_EXIT_IO_SMI              5u
#define VMX_EXIT_OTHER_SMI           6u
#define VMX_EXIT_INTERRUPT_WINDOW    7u
#define VMX_EXIT_NMI_WINDOW          8u
#define VMX_EXIT_TASK_SWITCH         9u
#define VMX_EXIT_CPUID               10u
#define VMX_EXIT_GETSEC              11u
#define VMX_EXIT_HLT                 12u
#define VMX_EXIT_INVD                13u
#define VMX_EXIT_INVLPG              14u
#define VMX_EXIT_RDPMC               15u
#define VMX_EXIT_RDTSC               16u
#define VMX_EXIT_RSM                 17u
#define VMX_EXIT_VMCALL              18u
#define VMX_EXIT_VMCLEAR             19u
#define VMX_EXIT_VMLAUNCH            20u
#define VMX_EXIT_VMPTRLD             21u
#define VMX_EXIT_VMPTRST             22u
#define VMX_EXIT_VMREAD              23u
#define VMX_EXIT_VMRESUME            24u
#define VMX_EXIT_VMWRITE             25u
#define VMX_EXIT_VMXOFF              26u
#define VMX_EXIT_VMXON               27u
#define VMX_EXIT_CR_ACCESS           28u
#define VMX_EXIT_MOV_DR              29u
#define VMX_EXIT_IO                  30u
#define VMX_EXIT_RDMSR               31u
#define VMX_EXIT_WRMSR               32u
#define VMX_EXIT_INVALID_GUEST_STATE 33u // VM entry failed on a guest-state check
#define VMX_EXIT_MSR_LOADING         34u
#define VMX_EXIT_MWAIT               36u
#define VMX_EXIT_MONITOR_TRAP_FLAG   37u
#define VMX_EXIT_MONITOR             39u
#define VMX_EXIT_PAUSE               40u
#define VMX_EXIT_MACHINE_CHECK       41u // VM entry failed on a machine check
#define VMX_EXIT_TPR_BELOW_THRESHOLD 43u
#define VMX_EXIT_APIC_ACCESS         44u
#define VMX_EXIT_VIRTUALIZED_EOI     45u
#define VMX_EXIT_GDTR_IDTR_ACCESS    46u
#define VMX_EXIT_LDTR_TR_ACCESS      47u
#define VMX_EXIT_EPT_VIOLATION       48u
#define VMX_EXIT_EPT_MISCONFIG       49u
#define VMX_EXIT_INVEPT              50u
#define VMX_EXIT_RDTSCP              51u
#define VMX_EXIT_PREEMPTION_TIMER    52u
#define VMX_EXIT_INVVPID             53u
#define VMX_EXIT_WBINVD              54u
#define VMX_EXIT_XSETBV              55u
#define VMX_EXIT_APIC_WRITE          56u
#define VMX_EXIT_RDRAND              57u
#define VMX_EXIT_INVPCID             58u
#define VMX_EXIT_VMFUNC              59u
#define VMX_EXIT_ENCLS               60u
#define VMX_EXIT_RDSEED              61u
#define VMX_EXIT_PML_FULL            62u
#define VMX_EXIT_XSAVES              63u
#define VMX_EXIT_XRSTORS             64u
#define VMX_EXIT_PCONFIG             65u
#define VMX_EXIT_UMWAIT              67u
#define VMX_EXIT_TPAUSE              68u
#define VMX_EXIT_LOADIWKEY           69u
#define VMX_EXIT_ENCLV               70u
#define VMX_EXIT_BUS_LOCK            74u
#define VMX_EXIT_INSTRUCTION_TIMEOUT 75u
#define VMX_EXIT_REASON_COUNT        76u // one past the highest reason named here

// Exit qualification of a control-register access.
// SDM Vol. 3C, "Exit Qualification for Control-Register Accesses" (Table 28-3).
#define VMX_CR_QUAL_CR_MASK       0x0000000Fu // which CR
#define VMX_CR_QUAL_TYPE_SHIFT    4
#define VMX_CR_QUAL_TYPE_MASK     0x00000030u
#define VMX_CR_QUAL_GPR_SHIFT     8
#define VMX_CR_QUAL_GPR_MASK      0x00000F00u // the GPR operand, numbered as gpr_t
#define VMX_CR_ACCESS_MOV_TO      0u
#define VMX_CR_ACCESS_MOV_FROM    1u
#define VMX_CR_ACCESS_CLTS        2u
#define VMX_CR_ACCESS_LMSW        3u

// Exit qualification of an EPT violation: what the access was, and what the
// EPT entries allowed. SDM Vol. 3C, "Exit Qualification for EPT Violations"
// (Table 28-7).
#define VMX_EPT_QUAL_READ           (1ull << 0)
#define VMX_EPT_QUAL_WRITE          (1ull << 1)
#define VMX_EPT_QUAL_FETCH          (1ull << 2)
#define VMX_EPT_QUAL_READABLE       (1ull << 3)
#define VMX_EPT_QUAL_WRITABLE       (1ull << 4)
#define VMX_EPT_QUAL_EXECUTABLE     (1ull << 5)
#define VMX_EPT_QUAL_LINEAR_VALID   (1ull << 7) // the guest-linear address field is valid

// VM-instruction error numbers. SDM Vol. 3C, "VM-Instruction Error Numbers".
#define VMX_ERROR_VMCALL_IN_ROOT              1u
#define VMX_ERROR_VMCLEAR_INVALID_ADDRESS     2u
#define VMX_ERROR_VMCLEAR_VMXON_POINTER       3u
#define VMX_ERROR_VMLAUNCH_NONCLEAR_VMCS      4u
#define VMX_ERROR_VMRESUME_NONLAUNCHED_VMCS   5u
#define VMX_ERROR_VMRESUME_AFTER_VMXOFF       6u
#define VMX_ERROR_ENTRY_INVALID_CONTROLS      7u
#define VMX_ERROR_ENTRY_INVALID_HOST_STATE    8u
#define VMX_ERROR_VMPTRLD_INVALID_ADDRESS     9u
#define VMX_ERROR_VMPTRLD_VMXON_POINTER       10u
#define VMX_ERROR_VMPTRLD_BAD_REVISION        11u
#define VMX_ERROR_UNSUPPORTED_FIELD           12u
#define VMX_ERROR_VMWRITE_READ_ONLY           13u
#define VMX_ERROR_VMXON_IN_ROOT               15u
#define VMX_ERROR_ENTRY_EVENTS_BLOCKED_MOV_SS 26u
#define VMX_ERROR_INVALID_INVEPT_INVVPID      28u

// The extended-page-table pointer, VMCS_EPT_POINTER.
// SDM Vol. 3C, "Extended-Page-Table Pointer (EPTP)".
#define VMX_EPTP_MEM_TYPE_UC        0ull
#define VMX_EPTP_MEM_TYPE_WB        6ull
#define VMX_EPTP_MEM_TYPE_MASK      0x7ull
#define VMX_EPTP_WALK_LENGTH_SHIFT  3      // bits 5:3: levels minus 1
#define VMX_EPTP_WALK_LENGTH_MASK   0x38ull
#define VMX_EPTP_ACCESSED_DIRTY     (1ull << 6)
#define VMX_EPTP_RESERVED_LOW_MASK  0xF80ull // bits 11:7 must be 0 (bit 7 is supervisor shadow-stack control, unused)

// INVEPT and INVVPID types. SDM Vol. 3C, "INVEPT— Invalidate Translations
// Derived from EPT" and "INVVPID— Invalidate Translations Based on VPID".
#define VMX_INVEPT_SINGLE_CONTEXT  1ull
#define VMX_INVEPT_ALL_CONTEXT     2ull
#define VMX_INVVPID_ADDRESS        0ull
#define VMX_INVVPID_SINGLE_CONTEXT 1ull
#define VMX_INVVPID_ALL_CONTEXT    2ull

// The MSR bitmap: one 4 KiB page, four 1 KiB quarters. A 1 bit makes RDMSR or
// WRMSR of that MSR exit. MSRs outside both ranges always exit.
// SDM Vol. 3C, "MSR-Bitmap Address".
#define VMX_MSR_BITMAP_READ_LOW    0x000u // MSRs 0x00000000-0x00001FFF
#define VMX_MSR_BITMAP_READ_HIGH   0x400u // MSRs 0xC0000000-0xC0001FFF
#define VMX_MSR_BITMAP_WRITE_LOW   0x800u
#define VMX_MSR_BITMAP_WRITE_HIGH  0xC00u

// Each entry of an MSR-load or MSR-store area: 16 bytes, and the area is
// 16-byte aligned. SDM Vol. 3C, "VM-Exit Control Fields".
#define VMX_MSR_ENTRY_SIZE       16ull
#define VMX_MSR_AREA_ALIGN_MASK  0xFull
#define VMX_MSR_LOW_LAST           0x00001FFFu
#define VMX_MSR_HIGH_FIRST         0xC0000000u
#define VMX_MSR_HIGH_LAST          0xC0001FFFu

// The default1 class of each control word: controls the first VMX CPUs fixed to
// 1. On a CPU whose IA32_VMX_BASIC reports the TRUE capability MSRs, some of
// them may be 0, and software that doesn't know a control should leave it at 1.
// SDM Vol. 3D, "Reserved Controls and Default Settings", and the sections on
// each capability MSR that follow it.
#define VMX_PIN_DEFAULT1   0x00000016u // bits 1, 2, 4
#define VMX_PROC_DEFAULT1  0x0401E172u // bits 1, 4-6, 8, 13-16, 26
#define VMX_EXIT_DEFAULT1  0x00036DFFu // bits 0-8, 10, 11, 13, 14, 16, 17
#define VMX_ENTRY_DEFAULT1 0x000011FFu // bits 0-8, 12

#endif // VMX_VMCS_H
