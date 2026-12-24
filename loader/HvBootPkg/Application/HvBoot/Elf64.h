/** @file Minimal ELF64 definitions needed to load an x86_64 executable. **/

#ifndef HVBOOT_ELF64_H_
#define HVBOOT_ELF64_H_

#include <Uefi.h>

#define EI_NIDENT      16
#define EI_CLASS       4
#define EI_DATA        5
#define EI_VERSION     6

#define ELFMAG0        0x7F
#define ELFMAG1        'E'
#define ELFMAG2        'L'
#define ELFMAG3        'F'
#define ELFCLASS64     2
#define ELFDATA2LSB    1
#define EV_CURRENT     1

#define ET_EXEC        2
#define EM_X86_64      62

#define PT_LOAD        1
#define PT_NOTE        4

typedef struct {
  UINT8   e_ident[EI_NIDENT];
  UINT16  e_type;
  UINT16  e_machine;
  UINT32  e_version;
  UINT64  e_entry;
  UINT64  e_phoff;
  UINT64  e_shoff;
  UINT32  e_flags;
  UINT16  e_ehsize;
  UINT16  e_phentsize;
  UINT16  e_phnum;
  UINT16  e_shentsize;
  UINT16  e_shnum;
  UINT16  e_shstrndx;
} ELF64_EHDR;

typedef struct {
  UINT32  p_type;
  UINT32  p_flags;
  UINT64  p_offset;
  UINT64  p_vaddr;
  UINT64  p_paddr;
  UINT64  p_filesz;
  UINT64  p_memsz;
  UINT64  p_align;
} ELF64_PHDR;

#endif // HVBOOT_ELF64_H_
