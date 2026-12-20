/* TinyKuznixOS - foreign syscall ABIs: per-task ABI personalities (FreeBSD, OpenBSD, NetBSD, Darwin, Windows, Zircon) */
#pragma once
#include "../tk.h"

/* task->abi. The four BSD-style ABIs stay contiguous: ABI_FREEBSD..ABI_DARWIN minus one indexes abi_tables.h. */
enum { ABI_LINUX = 0, ABI_FREEBSD, ABI_OPENBSD, ABI_NETBSD, ABI_DARWIN, ABI_WINDOWS, ABI_ZIRCON, ABI_COUNT };

extern const char *const abi_name[ABI_COUNT];
int abi_compiled(int abi);        /* 1 if the ABI is built into this kernel (menuconfig: ABI_*) */
int abi_from_name(const char *s); /* "freebsd", "darwin", ... -> ABI_*, -1 if unknown */
s64 abi_syscall(struct regs *r);  /* syscall entry for a task whose abi != ABI_LINUX; returns the new rax */

/* arguments of tk_build_stack (elf.c): the auxv values of the loaded image */
struct stack_in { u64 phdr, phent, phnum, base, entry; };

/* helpers exported by elf.c for the PE / Mach-O loaders */
struct inode *tk_find_exec(const char *path, int *err);
int tk_put_user(struct mm *mm, u64 va, const void *src, u64 n);
int tk_get_user(struct mm *mm, u64 va, void *dst, u64 n);
int tk_build_stack(struct mm *mm, const char *path, int argc, char **argv, int envc, char **envp, const struct stack_in *si, u64 *sp_out);

/* loaders (abi_load.c): 0 on success, -ENOEXEC if the file is not a supported image of that kind.  The caller keeps its inode reference. */
int pe_load(struct inode *ino, const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out);
int macho_load(struct inode *ino, const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out);

/* per-ABI syscall handlers */
s64 bsd_syscall(struct regs *r, int abi);
s64 darwin_syscall(struct regs *r);
s64 win_syscall(struct regs *r);
s64 zx_syscall(struct regs *r);
void win_exec_setup(u64 *abi_a);

/* ---- Windows: PE import shim ----
 * A PE's imports are bound by pe_load to 16-byte thunks in a stub page ("mov r10,rcx; mov eax,N; syscall; ret", the same
 * shape ntdll uses).  N < 0x1000 is an NT service number (Windows 10/11 x64, abi_tables.h); N >= 0x1000 is TinyKuznixOS's
 * Win32 shim (kernel32 / msvcrt subset, implemented in the kernel: abi_win.c). */
#define WIN_SHIM_BASE 0x1000
int win_shim_lookup(const char *name);    /* -> shim number (>= WIN_SHIM_BASE) or -1 */
int win_shim_missing(void);               /* number of the "unimplemented import" shim */
int win_nt_lookup(const char *name);      /* -> NT service number, or -1 */
int win_shim_exit(void);                  /* number of ExitProcess (used by the return-from-entry thunk) */

/* ---- Zircon: TinyKuznixOS numbering (the real vDSO numbers are private and change between releases) ----
 * Calls follow the Zircon x86-64 convention: number in rax; args rdi, rsi, rdx, r10, r8, r9, r12, r13; result (zx_status_t) in rax.
 * userland/tkzx.h has the C wrappers. */
enum {
    TKZX_process_exit = 1, TKZX_thread_exit, TKZX_debug_write, TKZX_debug_read, TKZX_clock_get_monotonic, TKZX_clock_get,
    TKZX_nanosleep, TKZX_ticks_get, TKZX_ticks_per_second, TKZX_cprng_draw, TKZX_handle_close, TKZX_handle_duplicate,
    TKZX_vmo_create, TKZX_vmo_get_size, TKZX_vmar_map, TKZX_vmar_unmap, TKZX_vmar_protect, TKZX_futex_wait, TKZX_futex_wake,
    TKZX_system_get_num_cpus, TKZX_COUNT
};
