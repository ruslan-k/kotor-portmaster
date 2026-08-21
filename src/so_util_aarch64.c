/*
 * so_util_aarch64.c (AArch64 / ELF64) -- carrega e faz hook de .so Android arm64-v8a
 *
 * Port do so_util arm64 do framework nextos_ports_android p/ ARM 32-bit.
 * Diferenças-chave vs arm64:
 *   - Elf64_*, ELFCLASS64, EM_AARCH64
 *   - RELA relocations (.rela.dyn/.rela.plt), as used by arm64-v8a.
 *   - R_AARCH64_* relocations and AArch64 literal-load hooks.
 */
#include <assert.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "error.h"
#include "so_util.h"
#include "util.h"

#ifndef EM_AARCH64
#define EM_AARCH64 183
#endif
#ifndef R_AARCH64_ABS64
#define R_AARCH64_ABS64 257
#endif
#ifndef R_AARCH64_GLOB_DAT
#define R_AARCH64_GLOB_DAT 1025
#endif
#ifndef R_AARCH64_JUMP_SLOT
#define R_AARCH64_JUMP_SLOT 1026
#endif
#ifndef R_AARCH64_RELATIVE
#define R_AARCH64_RELATIVE 1027
#endif

void *text_base;
size_t text_size;

void *data_base, *data_virtbase;
size_t data_size;

static void *load_base, *load_virtbase;
static size_t load_size;

static void *so_base;

static Elf64_Ehdr *elf_hdr;
static Elf64_Phdr *prog_hdr;
static Elf64_Shdr *sec_hdr;
static Elf64_Sym *syms;
static int num_syms;

static char *shstrtab;
static char *dynstrtab;

/* Hook ARM 32-bit. Detecta Thumb pelo bit0 do endereço (ponteiros Thumb têm LSB=1). */
void hook_aarch64(uintptr_t addr, uintptr_t dst) {
  /* ldr x16, #8; br x16; .quad dst */
  uint32_t *hook = (uint32_t *)addr;
  if (!hook || (addr & 3u))
    return;
  hook[0] = 0x58000050u;
  hook[1] = 0xd61f0200u;
  *(uint64_t *)(hook + 2) = (uint64_t)dst;
}

void so_make_text_writable(void) {
  const size_t text_asize = ALIGN_MEM(text_size, 0x1000);
  if (mprotect(text_base, text_asize,
               PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    debugPrintf("Warning: Could not make text segment writable\n");
  }
}

void so_make_text_executable(void) {
  const size_t text_asize = ALIGN_MEM(text_size, 0x1000);
  if (mprotect(text_base, text_asize, PROT_READ | PROT_EXEC) != 0) {
    debugPrintf("Warning: Could not restore text segment permissions\n");
  }
}

void so_flush_caches(void) {
  __builtin___clear_cache((char *)load_virtbase,
                          (char *)load_virtbase + load_size);
}

void so_free_temp(void) {
  free(so_base);
  so_base = NULL;
}

static inline size_t round_up(size_t x, size_t a) {
  return (x + a - 1) & ~(a - 1);
}

static int protect_range(void *start, size_t len, int prot) {
  int ps = getpagesize();
  if (ps <= 0)
    ps = 4096;
  uintptr_t addr = (uintptr_t)start;
  uintptr_t page_base = addr & ~((uintptr_t)ps - 1);
  size_t head = addr - page_base;
  size_t plen = round_up(len + head, (size_t)ps);
  if (mprotect((void *)page_base, plen, prot) != 0) {
    debugPrintf("mprotect(%p, %zu, 0x%x) failed: %s\n", (void *)page_base, plen,
                prot, strerror(errno));
    return -1;
  }
  return 0;
}

void so_finalize(void) {
  if (protect_range(text_base, text_size, PROT_READ | PROT_EXEC) != 0) {
    fatal_error("Error: could not set RX on text at %p (size %zu)", text_base,
                text_size);
  }
  if (protect_range(data_base, data_size, PROT_READ | PROT_WRITE) != 0) {
    fatal_error("Error: could not set RW on data at %p (size %zu)", data_base,
                data_size);
  }
}

int so_load(const char *filename, void *base, size_t max_size) {
  int res = 0;
  size_t so_size = 0;
  int text_segno = -1;
  int data_segno = -1;

  debugPrintf("so_load: Opening %s\n", filename);
  FILE *fd = fopen(filename, "rb");
  if (fd == NULL) {
    debugPrintf("so_load: Failed to open file\n");
    return -1;
  }

  fseek(fd, 0, SEEK_END);
  so_size = ftell(fd);
  fseek(fd, 0, SEEK_SET);
  debugPrintf("so_load: File size: %zu bytes\n", so_size);

  so_base = malloc(so_size);
  if (!so_base) {
    fclose(fd);
    return -2;
  }

  if (fread(so_base, so_size, 1, fd) != 1) {
    fclose(fd);
    free(so_base);
    return -3;
  }
  fclose(fd);

  if (memcmp(so_base, ELFMAG, SELFMAG) != 0) {
    debugPrintf("so_load: Not a valid ELF file\n");
    res = -1;
    goto err_free_so;
  }

  elf_hdr = (Elf64_Ehdr *)so_base;

  if (elf_hdr->e_ident[EI_CLASS] != ELFCLASS64) {
    debugPrintf("so_load: Not a 32-bit ELF file\n");
    res = -1;
    goto err_free_so;
  }

  if (elf_hdr->e_machine != EM_AARCH64) {
    debugPrintf("so_load: Not an ARM ELF (machine=%d)\n", elf_hdr->e_machine);
    res = -1;
    goto err_free_so;
  }

  debugPrintf("so_load: ELF32 ARM, %d program headers, %d section headers\n",
              elf_hdr->e_phnum, elf_hdr->e_shnum);

  if (elf_hdr->e_phoff + (elf_hdr->e_phnum * sizeof(Elf64_Phdr)) > so_size) {
    debugPrintf("so_load: Program headers extend beyond file\n");
    res = -1;
    goto err_free_so;
  }

  prog_hdr = (Elf64_Phdr *)((uintptr_t)so_base + elf_hdr->e_phoff);

  if (elf_hdr->e_shoff + (elf_hdr->e_shnum * sizeof(Elf64_Shdr)) > so_size) {
    debugPrintf("so_load: Section headers extend beyond file\n");
    res = -1;
    goto err_free_so;
  }

  sec_hdr = (Elf64_Shdr *)((uintptr_t)so_base + elf_hdr->e_shoff);

  if (elf_hdr->e_shstrndx >= elf_hdr->e_shnum) {
    debugPrintf("so_load: Invalid string table index\n");
    res = -1;
    goto err_free_so;
  }

  shstrtab =
      (char *)((uintptr_t)so_base + sec_hdr[elf_hdr->e_shstrndx].sh_offset);

  int writable_segno = -1;
  Elf64_Addr image_end = 0;
  for (int i = 0; i < elf_hdr->e_phnum; i++) {
    if (prog_hdr[i].p_type != PT_LOAD)
      continue;
    Elf64_Addr end = prog_hdr[i].p_vaddr + prog_hdr[i].p_memsz;
    if (end > image_end)
      image_end = end;
    if ((prog_hdr[i].p_flags & PF_X) != 0)
      text_segno = i;
    if ((prog_hdr[i].p_flags & PF_W) != 0)
      writable_segno = i;
  }
  data_segno = writable_segno;
  if (text_segno < 0 || data_segno < 0)
    goto err_free_so;
  load_size = ALIGN_MEM((size_t)image_end, 0x1000);
  debugPrintf("so_load: Total load size: %zu bytes (max: %zu)\n", load_size,
              max_size);
  if (load_size > max_size) {
    res = -3;
    goto err_free_so;
  }

  load_base = base;
  if (!load_base)
    goto err_free_so;

  memset(load_base, 0, load_size);
  load_virtbase = load_base;
  debugPrintf("so_load: load base = %p\n", load_virtbase);

  /* Copy every PT_LOAD segment. AArch64 Android places .dynsym/.rela.dyn in
   * the leading read-only segment, so copying only text+data loses relocations. */
  for (int i = 0; i < elf_hdr->e_phnum; i++) {
    if (prog_hdr[i].p_type != PT_LOAD || prog_hdr[i].p_filesz == 0)
      continue;
    void *dst = (void *)((uintptr_t)load_base + (uintptr_t)prog_hdr[i].p_vaddr);
    const void *src = (const void *)((uintptr_t)so_base + prog_hdr[i].p_offset);
    memcpy(dst, src, (size_t)prog_hdr[i].p_filesz);
  }

  text_size = (size_t)prog_hdr[text_segno].p_memsz;
  text_base = (void *)((uintptr_t)load_base + (uintptr_t)prog_hdr[text_segno].p_vaddr);
  load_virtbase = load_virtbase;
  data_size = (size_t)prog_hdr[data_segno].p_memsz;
  data_base = (void *)((uintptr_t)load_base + (uintptr_t)prog_hdr[data_segno].p_vaddr);
  data_virtbase = load_virtbase;

  syms = NULL;
  dynstrtab = NULL;

  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".dynsym") == 0) {
      syms = (Elf64_Sym *)(load_virtbase + sec_hdr[i].sh_addr);
      num_syms = sec_hdr[i].sh_size / sizeof(Elf64_Sym);
    } else if (strcmp(sh_name, ".dynstr") == 0) {
      dynstrtab = (char *)(load_virtbase + sec_hdr[i].sh_addr);
    }
  }

  if (syms == NULL || dynstrtab == NULL) {
    res = -2;
    goto err_free_load;
  }

  debugPrintf("so_load: %d dynamic symbols found\n", num_syms);
  return 0;

err_free_load:
  free(load_base);
err_free_so:
  free(so_base);
  return res;
}

/* RELA: AArch64 stores the relocation addend explicitly in r_addend. */
int so_relocate(void) {
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".rela.dyn") == 0 || strcmp(sh_name, ".rela.plt") == 0) {
      Elf64_Rela *rels =
          (Elf64_Rela *)(load_virtbase + sec_hdr[i].sh_addr);
      for (int j = 0; j < (int)(sec_hdr[i].sh_size / sizeof(Elf64_Rela)); j++) {
        uintptr_t *ptr = (uintptr_t *)((uintptr_t)load_virtbase + rels[j].r_offset);
        Elf64_Sym *sym = &syms[ELF64_R_SYM(rels[j].r_info)];
        int type = ELF64_R_TYPE(rels[j].r_info);
        switch (type) {
        case R_AARCH64_ABS64:
          /* S + A. Undefined symbols are resolved in so_resolve(). */
          if (sym->st_shndx != SHN_UNDEF)
            *ptr = (uintptr_t)load_virtbase + sym->st_value + rels[j].r_addend;
          break;
        case R_AARCH64_RELATIVE:
          /* B + A */
          *ptr = (uintptr_t)load_virtbase + rels[j].r_addend;
          break;
        case R_AARCH64_GLOB_DAT:
        case R_AARCH64_JUMP_SLOT:
          /* só resolve os DEFINIDOS aqui; UNDEF (imports) vão em so_resolve */
          if (sym->st_shndx != SHN_UNDEF)
            *ptr = (uintptr_t)load_virtbase + sym->st_value;
          break;
        default:
          fatal_error("Error: unknown relocation type: %x\n", type);
          break;
        }
      }
    }
  }
  return 0;
}

/* captura os símbolos EXPORTADOS (definidos, GLOBAL/WEAK) do módulo carregado
 * AGORA numa tabela DynLibFunction (nome→endereço resolvido). Usado p/ resolver
 * módulos posteriores contra este (ex: libapp resolve std::__ndk1 da libc++).
 * Cada módulo deve estar no seu próprio heap (não sobrescrever) p/ os ponteiros
 * de nome (na .dynstr do módulo) seguirem válidos. */
DynLibFunction *so_snapshot_symbols(int *out_count) {
  int n = 0;
  for (int i = 0; i < num_syms; i++) {
    if (syms[i].st_shndx == SHN_UNDEF || syms[i].st_value == 0 ||
        syms[i].st_name == 0)
      continue;
    int bind = ELF64_ST_BIND(syms[i].st_info);
    if (bind != STB_GLOBAL && bind != STB_WEAK)
      continue;
    n++;
  }
  DynLibFunction *tbl = malloc(sizeof(DynLibFunction) * (n > 0 ? n : 1));
  if (!tbl) { if (out_count) *out_count = 0; return NULL; }
  int k = 0;
  for (int i = 0; i < num_syms; i++) {
    if (syms[i].st_shndx == SHN_UNDEF || syms[i].st_value == 0 ||
        syms[i].st_name == 0)
      continue;
    int bind = ELF64_ST_BIND(syms[i].st_info);
    if (bind != STB_GLOBAL && bind != STB_WEAK)
      continue;
    tbl[k].symbol = dynstrtab + syms[i].st_name;
    tbl[k].func = (uintptr_t)load_base + syms[i].st_value;
    k++;
  }
  if (out_count) *out_count = k;
  return tbl;
}

int so_resolve(DynLibFunction *funcs, int num_funcs,
               int taint_missing_imports) {
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".rela.dyn") == 0 || strcmp(sh_name, ".rela.plt") == 0) {
      Elf64_Rela *rels =
          (Elf64_Rela *)(load_virtbase + sec_hdr[i].sh_addr);
      for (int j = 0; j < (int)(sec_hdr[i].sh_size / sizeof(Elf64_Rela)); j++) {
        uintptr_t *ptr = (uintptr_t *)((uintptr_t)load_virtbase + rels[j].r_offset);
        Elf64_Sym *sym = &syms[ELF64_R_SYM(rels[j].r_info)];
        int type = ELF64_R_TYPE(rels[j].r_info);
        switch (type) {
        case R_AARCH64_GLOB_DAT:
        case R_AARCH64_JUMP_SLOT:
        case R_AARCH64_ABS64: {
          if (sym->st_shndx == SHN_UNDEF) {
            const uintptr_t addend =
                type == R_AARCH64_ABS64 ? (uintptr_t)rels[j].r_addend : 0;
            if (taint_missing_imports)
              *ptr = rels[j].r_offset;
            char *name = dynstrtab + sym->st_name;
            int found = 0;
            for (int k = 0; k < num_funcs; k++) {
              if (strcmp(name, funcs[k].symbol) == 0) {
                *ptr = funcs[k].func + addend;
                found = 1;
                break;
              }
            }
            if (!found) {
              /* fallback: resolve da glibc/libs linkadas no loader (libc, m,
               * dl, pthread, SDL2, EGL, GLESv2) — cobre os ~188 libc/GLES
               * triviais sem listar cada um. A TABELA tem prioridade (shims
               * nossos vencem); só cai aqui o que a tabela não tem. */
              void *p = dlsym(RTLD_DEFAULT, name);
              if (p) {
                *ptr = (uintptr_t)p + addend;
                found = 1;
              }
            }
            if (!found)
              fprintf(stderr,
                      "*** UNRESOLVED import: \"%s\" (GOT offset 0x%x) ***\n",
                      name, (unsigned long long)rels[j].r_offset);
          }
          break;
        }
        default:
          break;
        }
      }
    }
  }
  return 0;
}

void so_execute_init_array(void) {
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".init_array") == 0) {
      int (**init_array)() =
          (void *)((uintptr_t)load_virtbase + sec_hdr[i].sh_addr);
      for (int j = 0; j < (int)(sec_hdr[i].sh_size / sizeof(void *)); j++) {
        if (init_array[j] != 0)
          init_array[j]();
      }
    }
  }
}

uintptr_t so_find_addr(const char *symbol) {
  for (int i = 0; i < num_syms; i++) {
    char *name = dynstrtab + syms[i].st_name;
    if (strcmp(name, symbol) == 0)
      return (uintptr_t)load_virtbase + syms[i].st_value;
  }
  fatal_error("Error: could not find symbol: %s\n", symbol);
  return 0;
}

uintptr_t so_find_addr_safe(const char *symbol) {
  for (int i = 0; i < num_syms; i++) {
    char *name = dynstrtab + syms[i].st_name;
    if (strcmp(name, symbol) == 0)
      return (uintptr_t)load_virtbase + syms[i].st_value;
  }
  return 0;
}

uintptr_t so_find_addr_rx(const char *symbol) {
  for (int i = 0; i < num_syms; i++) {
    char *name = dynstrtab + syms[i].st_name;
    if (strcmp(name, symbol) == 0)
      return (uintptr_t)load_virtbase + syms[i].st_value;
  }
  fatal_error("Error: could not find symbol: %s\n", symbol);
  return 0;
}

uintptr_t so_find_rel_addr(const char *symbol) {
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".rela.dyn") == 0 || strcmp(sh_name, ".rela.plt") == 0) {
      Elf64_Rela *rels =
          (Elf64_Rela *)(load_virtbase + sec_hdr[i].sh_addr);
      for (int j = 0; j < (int)(sec_hdr[i].sh_size / sizeof(Elf64_Rela)); j++) {
        Elf64_Sym *sym = &syms[ELF64_R_SYM(rels[j].r_info)];
        int type = ELF64_R_TYPE(rels[j].r_info);
        if (type == R_AARCH64_GLOB_DAT || type == R_AARCH64_JUMP_SLOT ||
            type == R_AARCH64_ABS64) {
          char *name = dynstrtab + sym->st_name;
          if (strcmp(name, symbol) == 0)
            return (uintptr_t)load_virtbase + rels[j].r_offset;
        }
      }
    }
  }
  fatal_error("Error: could not find symbol: %s\n", symbol);
  return 0;
}

uintptr_t so_find_rel_addr_safe(const char *symbol) {
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *sh_name = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".rela.dyn") == 0 || strcmp(sh_name, ".rela.plt") == 0) {
      Elf64_Rela *rels =
          (Elf64_Rela *)(load_virtbase + sec_hdr[i].sh_addr);
      for (int j = 0; j < (int)(sec_hdr[i].sh_size / sizeof(Elf64_Rela)); j++) {
        Elf64_Sym *sym = &syms[ELF64_R_SYM(rels[j].r_info)];
        int type = ELF64_R_TYPE(rels[j].r_info);
        if (type == R_AARCH64_GLOB_DAT || type == R_AARCH64_JUMP_SLOT ||
            type == R_AARCH64_ABS64) {
          char *name = dynstrtab + sym->st_name;
          if (strcmp(name, symbol) == 0)
            return (uintptr_t)load_virtbase + rels[j].r_offset;
        }
      }
    }
  }
  return 0;
}

DynLibFunction *so_find_import(DynLibFunction *funcs, int num_funcs,
                               const char *name) {
  for (int i = 0; i < num_funcs; ++i)
    if (!strcmp(funcs[i].symbol, name))
      return &funcs[i];
  return NULL;
}

/* AArch64 uses DWARF/compact unwind metadata rather than ARM.exidx. Keep the
 * public API fail-closed until the native unwinder registration is added. */
int so_current_exidx(uintptr_t *out_text_lo, uintptr_t *out_text_hi,
                     uintptr_t *out_exidx, int *out_count) {
  uintptr_t exidx = 0, lo = 0, hi = 0;
  int count = 0;
  if (!sec_hdr || !shstrtab)
    return -1;
  for (int i = 0; i < elf_hdr->e_shnum; i++) {
    char *nm = shstrtab + sec_hdr[i].sh_name;
    if (strcmp(nm, ".text") == 0) {
      lo = (uintptr_t)load_virtbase + sec_hdr[i].sh_addr;
      hi = lo + sec_hdr[i].sh_size;
    }
  }
  if (!lo) { lo = (uintptr_t)load_virtbase; hi = lo + text_size; }
  if (out_text_lo) *out_text_lo = lo;
  if (out_text_hi) *out_text_hi = hi;
  if (out_exidx) *out_exidx = exidx;
  if (out_count) *out_count = count;
  (void)exidx;
  (void)count;
  return -1;
}

int so_unload(void) {
  if (load_base == NULL)
    return -1;
  if (so_base)
    so_free_temp();
  if (munmap(load_base, load_size) != 0)
    fatal_error("Error: could not unmap library memory");
  return 0;
}
