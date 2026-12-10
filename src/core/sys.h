/* TinyKuznixOS - private header shared by the syscall implementation files */
#pragma once
#include "../tk.h"

#define A0 (r->rdi)
#define A1 (r->rsi)
#define A2 (r->rdx)
#define A3 (r->r10)
#define A4 (r->r8)
#define A5 (r->r9)
#define PATH_MAX 512

/* each returns the syscall result and sets *ok = 1 if it handled the number */
s64 fs_syscall(int nr, struct regs *r, int *ok);
s64 proc_syscall(int nr, struct regs *r, int *ok);
s64 ipc_syscall(int nr, struct regs *r, int *ok);

struct inode *cwd_inode(void);
s64 get_path(u64 up, char *kp);
int resolve_at(int dirfd, u64 upath, int flags, struct inode **out);

void futex_wake_addr(struct mm *mm, u64 addr, int n);
extern char hostname[65], domainname[65];
