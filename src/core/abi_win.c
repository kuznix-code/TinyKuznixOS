/* TinyKuznixOS - Windows ABI: NT system services + a kernel-side Win32 (kernel32 / msvcrt subset) shim.
 *
 * pe_load (abi_load.c) binds a PE's imports to 16-byte thunks "mov r10,rcx; mov eax,N; syscall; ret".  N < 0x1000 is a Windows 10/11 x64 NT service
 * number (the ntdll Nt and Zw exports); N >= 0x1000 is a shim function below, which stands in for the DLL export of the same name.
 * Win64 arguments: r10 (was rcx), rdx, r8, r9, then the stack: the 5th is at [rsp+0x28] (the thunk was called, so [rsp] is its return address).
 * Handles are (fd+1)*4.  No TEB/GS, no SEH, no TLS callbacks, no CRT startup: freestanding / minimal-import console programs only (docs/ABI.md). */
#include "abi.h"
#include "abi_tables.h"

s64 tk_syscall_dispatch(struct regs *r);

#define ST_SUCCESS 0
#define ST_NOT_IMPL ((s64)(s32)0xC0000002)
#define ST_INVALID_HANDLE ((s64)(s32)0xC0000008)
#define ST_INVALID_PARAM ((s64)(s32)0xC000000D)
#define ST_NO_SUCH_FILE ((s64)(s32)0xC000000F)
#define ST_EOF ((s64)(s32)0xC0000011)
#define ST_NO_MEMORY ((s64)(s32)0xC0000017)
#define ST_ACCESS_DENIED ((s64)(s32)0xC0000022)
#define ST_NAME_NOT_FOUND ((s64)(s32)0xC0000034)
#define ST_NAME_COLLISION ((s64)(s32)0xC0000035)
#define ST_UNSUCCESSFUL ((s64)(s32)0xC0000001)

#if CONFIG_ABI_WINDOWS

enum {
    W_EXITPROCESS = WIN_SHIM_BASE, W_MISSING, W_GETSTDHANDLE, W_WRITEFILE, W_READFILE, W_WRITECONSOLEW, W_GETCMDA, W_GETCMDW,
    W_GETMODULEHANDLE, W_HEAPCREATE, W_GETPROCESSHEAP, W_HEAPALLOC, W_HEAPFREE, W_HEAPREALLOC, W_MALLOC, W_FREE, W_CALLOC, W_REALLOC,
    W_VIRTUALALLOC, W_VIRTUALFREE, W_VIRTUALPROTECT, W_GETLASTERROR, W_SETLASTERROR, W_SLEEP, W_TICK, W_TICK64, W_QPC, W_QPF,
    W_SYSTIMEFT, W_CREATEFILEA, W_CREATEFILEW, W_CLOSEHANDLE, W_GETFILESIZEEX, W_SETFILEPTREX, W_DELETEFILEA, W_GETSYSTEMINFO,
    W_NOOP0, W_NOOP1, W_PUTS, W_PUTCHAR, W_EXIT, W_ABORT, W_PRINTF, W_TERMPROC, W_CURPROC, W_PID, W_TID, W_CURTHREAD,
    W_COUNT
};

static const struct { const char *name; int id; } shims[] = {
    {"ExitProcess", W_EXITPROCESS}, {"GetStdHandle", W_GETSTDHANDLE}, {"WriteFile", W_WRITEFILE}, {"ReadFile", W_READFILE},
    {"WriteConsoleA", W_WRITEFILE}, {"WriteConsoleW", W_WRITECONSOLEW}, {"GetCommandLineA", W_GETCMDA}, {"GetCommandLineW", W_GETCMDW},
    {"GetModuleHandleA", W_GETMODULEHANDLE}, {"GetModuleHandleW", W_GETMODULEHANDLE}, {"HeapCreate", W_HEAPCREATE},
    {"GetProcessHeap", W_GETPROCESSHEAP}, {"HeapAlloc", W_HEAPALLOC}, {"HeapFree", W_HEAPFREE}, {"HeapReAlloc", W_HEAPREALLOC},
    {"malloc", W_MALLOC}, {"free", W_FREE}, {"calloc", W_CALLOC}, {"realloc", W_REALLOC}, {"VirtualAlloc", W_VIRTUALALLOC},
    {"VirtualFree", W_VIRTUALFREE}, {"VirtualProtect", W_VIRTUALPROTECT}, {"GetLastError", W_GETLASTERROR},
    {"SetLastError", W_SETLASTERROR}, {"Sleep", W_SLEEP}, {"GetTickCount", W_TICK}, {"GetTickCount64", W_TICK64},
    {"QueryPerformanceCounter", W_QPC}, {"QueryPerformanceFrequency", W_QPF}, {"GetSystemTimeAsFileTime", W_SYSTIMEFT},
    {"GetSystemTimePreciseAsFileTime", W_SYSTIMEFT}, {"CreateFileA", W_CREATEFILEA}, {"CreateFileW", W_CREATEFILEW},
    {"CloseHandle", W_CLOSEHANDLE}, {"GetFileSizeEx", W_GETFILESIZEEX}, {"SetFilePointerEx", W_SETFILEPTREX},
    {"DeleteFileA", W_DELETEFILEA}, {"GetSystemInfo", W_GETSYSTEMINFO}, {"InitializeCriticalSection", W_NOOP0},
    {"EnterCriticalSection", W_NOOP0}, {"LeaveCriticalSection", W_NOOP0}, {"DeleteCriticalSection", W_NOOP0},
    {"InitializeCriticalSectionAndSpinCount", W_NOOP1}, {"SetConsoleOutputCP", W_NOOP1}, {"SetConsoleMode", W_NOOP1},
    {"FlushFileBuffers", W_NOOP1}, {"_cexit", W_NOOP0}, {"fflush", W_NOOP0}, {"puts", W_PUTS}, {"putchar", W_PUTCHAR},
    {"exit", W_EXIT}, {"_exit", W_EXIT}, {"abort", W_ABORT}, {"printf", W_PRINTF}, {"TerminateProcess", W_TERMPROC},
    {"GetCurrentProcess", W_CURPROC}, {"GetCurrentProcessId", W_PID}, {"GetCurrentThreadId", W_TID}, {"GetCurrentThread", W_CURTHREAD},
};

int win_shim_lookup(const char *name) {
    for (unsigned i = 0; i < sizeof shims / sizeof shims[0]; i++)
        if (!strcmp(name, shims[i].name)) return shims[i].id;
    return -1;
}
int win_shim_missing(void) { return W_MISSING; }
int win_shim_exit(void) { return W_EXITPROCESS; }
int win_nt_lookup(const char *name) {
    if (name[0] == 'Z' && name[1] == 'w') {
        char t[64];
        int n = 0;
        t[n++] = 'N'; t[n++] = 't';
        for (const char *s = name + 2; *s && n < 62; s++) t[n++] = *s;
        t[n] = 0;
        return win_nt_lookup(t);
    }
    for (unsigned i = 0; i < sizeof nt_services / sizeof nt_services[0]; i++)
        if (!strcmp(name, nt_services[i].name)) return nt_services[i].nr;
    return -1;
}

/* ---- helpers ---- */
static s64 lxc(struct regs *r, int nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    struct regs c = *r;
    c.rdi = a0; c.rsi = a1; c.rdx = a2; c.r10 = a3; c.r8 = a4; c.r9 = a5;
    c.rax = (u64)nr;
    return tk_syscall_dispatch(&c);
}
static u64 arg(struct regs *r, int i) {
    switch (i) {
    case 0: return r->r10;
    case 1: return r->rdx;
    case 2: return r->r8;
    case 3: return r->r9;
    }
    u64 v = 0;
    if (copy_from_user(&v, r->rsp + 8 + 8 * (u64)i, 8)) return 0;
    return v;
}
static u64 scratch(struct regs *r) { return r->rsp - 0x1000; } /* user stack below rsp: free space (no red zone on Win64) */
static int h2fd(u64 h) {
    if (h == 0 || (h & 3) || h > 4 * 4096) return -1;
    return (int)(h / 4) - 1;
}
static u32 werr(s64 rc) { /* Linux errno -> Win32 error */
    switch (-rc) {
    case ENOENT: return 2; case EACCES: case EPERM: return 5; case EBADF: return 6; case ENOMEM: return 8;
    case EEXIST: return 80; case EISDIR: return 5; case ENOTDIR: return 267; default: return 87;
    }
}
static s64 nts(s64 rc) { /* Linux errno -> NTSTATUS */
    if (rc >= 0) return ST_SUCCESS;
    switch (-rc) {
    case ENOENT: return ST_NO_SUCH_FILE; case EACCES: case EPERM: return ST_ACCESS_DENIED; case EBADF: return ST_INVALID_HANDLE;
    case EEXIST: return ST_NAME_COLLISION; case ENOMEM: return ST_NO_MEMORY; case EINVAL: return ST_INVALID_PARAM;
    default: return ST_UNSUCCESSFUL;
    }
}
static u32 wprot(u32 p) {
    switch (p & 0xff) {
    case 0x01: return 0;
    case 0x02: return PROT_READ;
    case 0x04: case 0x08: return PROT_READ | PROT_WRITE;
    case 0x10: return PROT_EXEC;
    case 0x20: return PROT_READ | PROT_EXEC;
    case 0x40: case 0x80: return PROT_READ | PROT_WRITE | PROT_EXEC;
    }
    return PROT_READ | PROT_WRITE;
}

/* UTF-16 -> UTF-8 into kernel buffer; returns length */
static int w2u(char *dst, int max, const u16 *w, int n) {
    int o = 0;
    for (int i = 0; i < n && o < max - 4; i++) {
        u32 c = w[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (w[i + 1] - 0xDC00); i++; }
        if (c < 0x80) dst[o++] = (char)c;
        else if (c < 0x800) { dst[o++] = (char)(0xC0 | (c >> 6)); dst[o++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { dst[o++] = (char)(0xE0 | (c >> 12)); dst[o++] = (char)(0x80 | ((c >> 6) & 63)); dst[o++] = (char)(0x80 | (c & 63)); }
        else { dst[o++] = (char)(0xF0 | (c >> 18)); dst[o++] = (char)(0x80 | ((c >> 12) & 63)); dst[o++] = (char)(0x80 | ((c >> 6) & 63)); dst[o++] = (char)(0x80 | (c & 63)); }
    }
    dst[o] = 0;
    return o;
}

/* Win32/NT path (kernel buffer, UTF-8) -> POSIX path in place: "\??\C:\a\b" / "C:\a\b" / "a\b" -> "/a/b" or "a/b" */
static void fixpath(char *p) {
    char *s = p;
    if (s[0] == '\\' && s[1] == '?' && s[2] == '?' && s[3] == '\\') s += 4;
    if (((s[0] | 32) >= 'a' && (s[0] | 32) <= 'z') && s[1] == ':') s += 2;
    char *d = p;
    while (*s) { *d++ = *s == '\\' ? '/' : *s; s++; }
    *d = 0;
}

static s64 open_path(struct regs *r, char *kpath, u32 access, u32 disp) {
    fixpath(kpath);
    u64 sc = scratch(r);
    if (copy_to_user(sc, kpath, strlen(kpath) + 1)) return -EFAULT;
    int wr = (access & (0x40000000u | 0x10000000u | 2 | 4 | 0x120116)) != 0;
    int rd = (access & (0x80000000u | 0x10000000u | 1 | 0x120089)) != 0 || !wr;
    u32 fl = wr ? (rd ? 2 : 1) : 0;
    switch (disp) {
    case 1: break;
    case 2: fl |= O_CREAT | O_EXCL; break;
    case 3: fl |= O_CREAT; break;
    case 4: fl |= O_TRUNC; break;
    default: fl |= O_CREAT | O_TRUNC; break; /* SUPERSEDE, OVERWRITE_IF */
    }
    s64 fd = lxc(r, 2, sc, fl, 0644, 0, 0, 0);
    return fd < 0 ? fd : (s64)(u64)(((u64)fd + 1) * 4);
}

/* ---- Win32 heap: bump allocator over one lazily mapped arena (free is a no-op, memory is zero) ---- */
static u64 heap_alloc(struct regs *r, u64 n) {
    if (!n) n = 1;
    n = (n + 15) & ~15ULL;
    u64 *cur = &current->abi_a[2], *end = &current->abi_a[3];
    if (!*cur) {
        s64 m = lxc(r, 9, 0, 64u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, (u64)-1, 0);
        if (m < 0 && m > -4096) return 0;
        *cur = (u64)m; *end = (u64)m + (64u << 20);
    }
    if (*cur + n + 16 > *end) return 0;
    u64 p = *cur + 16;
    put_user_u64(*cur, n);
    *cur += n + 16;
    return p;
}
static u64 heap_size(u64 p) { u64 v = 0; if (!p || copy_from_user(&v, p - 16, 8)) return 0; return v; }

/* ---- write bytes to a handle; returns count or -errno ---- */
static s64 hwrite(struct regs *r, u64 h, u64 buf, u64 n) {
    int fd = h2fd(h);
    if (fd < 0) return -EBADF;
    return lxc(r, 1, (u64)fd, buf, n, 0, 0, 0);
}

/* minimal printf: %s %d %i %u %x %X %c %p %% with l / ll / z / h length modifiers; arguments after the format start at idx 1 */
static void fmt_num(char *o, int *n, u64 v, int base, int upper, int neg) {
    char t[24];
    int k = 0;
    if (!v) t[k++] = '0';
    while (v) { int d = (int)(v % (u64)base); t[k++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10); v /= (u64)base; }
    if (neg) o[(*n)++] = '-';
    while (k) o[(*n)++] = t[--k];
}
static s64 win_printf(struct regs *r) {
    char f[256], out[1024];
    int n = 0, ai = 1;
    s64 l = strncpy_from_user(f, arg(r, 0), sizeof f - 1);
    if (l < 0) return -1;
    f[l] = 0;
    for (char *p = f; *p && n < (int)sizeof out - 40; p++) {
        if (*p != '%') { out[n++] = *p; continue; }
        p++;
        int lng = 0;
        while (*p == 'l' || *p == 'z' || *p == 'h' || *p == 'I' || *p == 'j') { if (*p != 'h') lng = 1; p++; }
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '%') { out[n++] = '%'; continue; }
        if (!*p) break;
        u64 v = arg(r, ai++);
        switch (*p) {
        case 'd': case 'i': { s64 s = lng ? (s64)v : (s64)(s32)v; fmt_num(out, &n, s < 0 ? (u64)-s : (u64)s, 10, 0, s < 0); break; }
        case 'u': fmt_num(out, &n, lng ? v : (u32)v, 10, 0, 0); break;
        case 'x': fmt_num(out, &n, lng ? v : (u32)v, 16, 0, 0); break;
        case 'X': fmt_num(out, &n, lng ? v : (u32)v, 16, 1, 0); break;
        case 'p': out[n++] = '0'; out[n++] = 'x'; fmt_num(out, &n, v, 16, 0, 0); break;
        case 'c': out[n++] = (char)v; break;
        case 's': { char s[200]; s64 sl = v ? strncpy_from_user(s, v, sizeof s - 1) : -1; if (sl < 0) { memcpy(s, "(null)", 7); sl = 6; } else s[sl] = 0; if (n + sl < (s64)sizeof out) { memcpy(out + n, s, (u64)sl); n += (int)sl; } break; }
        default: out[n++] = '%'; out[n++] = *p;
        }
    }
    tty_write(out, (u64)n);
    return n;
}

static s64 shim(struct regs *r, int id) {
    u64 a0 = arg(r, 0), a1 = arg(r, 1), a2 = arg(r, 2), a3 = arg(r, 3);
    u64 *lasterr = &current->abi_a[5];
    switch (id) {
    case W_EXITPROCESS: case W_EXIT: do_exit_group((int)a0);
    case W_ABORT: do_exit_group(3);
    case W_TERMPROC: do_exit_group((int)a1);
    case W_MISSING: kprintf("abi: windows: call to an unresolved import\n"); *lasterr = 127; return 0;
    case W_GETSTDHANDLE: { s32 n = (s32)a0; if (n == -10) return 4; if (n == -11) return 8; if (n == -12) return 12; return -1; }
    case W_WRITEFILE: case W_READFILE: {
        int fd = h2fd(a0);
        s64 rc = fd < 0 ? -EBADF : lxc(r, id == W_WRITEFILE ? 1 : 0, (u64)fd, a1, a2, 0, 0, 0);
        if (rc < 0) { *lasterr = werr(rc); return 0; }
        if (a3) put_user_u32(a3, (u32)rc);
        return 1;
    }
    case W_WRITECONSOLEW: {
        u16 w[256]; char u[1100];
        u64 n = a2 > 256 ? 256 : a2;
        if (h2fd(a0) < 0 || copy_from_user(w, a1, n * 2)) { *lasterr = 6; return 0; }
        int ul = w2u(u, sizeof u, w, (int)n);
        u64 sc = scratch(r);
        copy_to_user(sc, u, (u64)ul);
        hwrite(r, a0, sc, (u64)ul);
        if (a3) put_user_u32(a3, (u32)n);
        return 1;
    }
    case W_GETCMDA: return (s64)current->abi_a[4];
    case W_GETCMDW: return (s64)current->abi_a[4] + 1024;
    case W_GETMODULEHANDLE: return a0 ? 0 : (s64)current->abi_a[0];
    case W_HEAPCREATE: case W_GETPROCESSHEAP: return 1;
    case W_HEAPALLOC: return (s64)heap_alloc(r, a2);
    case W_MALLOC: return (s64)heap_alloc(r, a0);
    case W_CALLOC: return (s64)heap_alloc(r, a0 * a1);
    case W_HEAPFREE: return 1;
    case W_FREE: return 0;
    case W_HEAPREALLOC: case W_REALLOC: {
        u64 old = id == W_REALLOC ? a0 : a2, n = id == W_REALLOC ? a1 : a3, p = heap_alloc(r, n), os = heap_size(old);
        if (!p) return 0;
        for (u64 o = 0; old && o < (os < n ? os : n); o += 256) { u8 b[256]; u64 c = (os < n ? os : n) - o; if (c > 256) c = 256; if (copy_from_user(b, old + o, c) || copy_to_user(p + o, b, c)) break; }
        return (s64)p;
    }
    case W_VIRTUALALLOC: {
        u64 sz = (a1 + PAGE - 1) & ~(PAGE - 1);
        if (!sz) return 0;
        u32 pr = wprot((u32)a3);
        if (a0 && mm_find_vma(current->mm, a0)) { mm_protect(current->mm, a0 & ~(PAGE - 1), sz, pr); return (s64)a0; } /* commit of reserved range */
        s64 m = lxc(r, 9, a0 & ~(PAGE - 1), sz, pr, MAP_PRIVATE | MAP_ANON | (a0 ? MAP_FIXED : 0), (u64)-1, 0);
        if (m < 0 && m > -4096) { *lasterr = 8; return 0; }
        return m;
    }
    case W_VIRTUALFREE: {
        if (!(a2 & 0x8000)) return 1; /* MEM_DECOMMIT: keep the pages */
        struct vma *v = mm_find_vma(current->mm, a0);
        u64 sz = a1 ? a1 : (v ? v->end - a0 : 0);
        return lxc(r, 11, a0, sz, 0, 0, 0, 0) ? 0 : 1;
    }
    case W_VIRTUALPROTECT: {
        if (a3) put_user_u32(a3, 4);
        return lxc(r, 10, a0 & ~(PAGE - 1), (a1 + PAGE - 1) & ~(PAGE - 1), wprot((u32)a2), 0, 0, 0) ? 0 : 1;
    }
    case W_GETLASTERROR: return (s64)*lasterr;
    case W_SETLASTERROR: *lasterr = a0; return 0;
    case W_SLEEP: { u64 sc = scratch(r); u64 ts[2] = {a0 / 1000, (a0 % 1000) * 1000000}; copy_to_user(sc, ts, 16); lxc(r, 35, sc, 0, 0, 0, 0, 0); return 0; }
    case W_TICK: return (s64)(u32)(uptime_us() / 1000);
    case W_TICK64: return (s64)(uptime_us() / 1000);
    case W_QPC: if (a0) put_user_u64(a0, uptime_us() * 10); return 1;
    case W_QPF: if (a0) put_user_u64(a0, 10000000); return 1;
    case W_SYSTIMEFT: { u64 t = realtime_us() * 10 + 116444736000000000ULL; if (a0) put_user_u64(a0, t); return 0; }
    case W_CREATEFILEA: case W_CREATEFILEW: {
        char p[300];
        if (id == W_CREATEFILEA) { s64 l = strncpy_from_user(p, a0, sizeof p - 1); if (l < 0) { *lasterr = 87; return -1; } p[l] = 0; }
        else { u16 w[150]; if (copy_from_user(w, a0, 2)) { *lasterr = 87; return -1; } int n = 0; while (n < 149) { if (copy_from_user(&w[n], a0 + (u64)n * 2, 2) || !w[n]) break; n++; } w2u(p, sizeof p, w, n); }
        s64 h = open_path(r, p, (u32)a1, (u32)arg(r, 4));
        if (h < 0) { *lasterr = werr(h); return -1; }
        return h;
    }
    case W_CLOSEHANDLE: { int fd = h2fd(a0); if (fd < 0) { *lasterr = 6; return 0; } if (fd > 2) lxc(r, 3, (u64)fd, 0, 0, 0, 0, 0); return 1; }
    case W_GETFILESIZEEX: {
        int fd = h2fd(a0);
        if (fd < 0) { *lasterr = 6; return 0; }
        s64 cur = lxc(r, 8, (u64)fd, 0, 1, 0, 0, 0), end = lxc(r, 8, (u64)fd, 0, 2, 0, 0, 0);
        if (cur >= 0) lxc(r, 8, (u64)fd, (u64)cur, 0, 0, 0, 0);
        if (end < 0) { *lasterr = werr(end); return 0; }
        put_user_u64(a1, (u64)end);
        return 1;
    }
    case W_SETFILEPTREX: {
        int fd = h2fd(a0);
        if (fd < 0 || a3 > 2) { *lasterr = 87; return 0; }
        s64 p = lxc(r, 8, (u64)fd, a1, a3, 0, 0, 0);
        if (p < 0) { *lasterr = werr(p); return 0; }
        if (a2) put_user_u64(a2, (u64)p);
        return 1;
    }
    case W_DELETEFILEA: { char p[300]; s64 l = strncpy_from_user(p, a0, sizeof p - 1); if (l < 0) return 0; p[l] = 0; fixpath(p); u64 sc = scratch(r); copy_to_user(sc, p, strlen(p) + 1); s64 rc = lxc(r, 87, sc, 0, 0, 0, 0, 0); if (rc < 0) { *lasterr = werr(rc); return 0; } return 1; }
    case W_GETSYSTEMINFO: { u32 si[12] = {0}; si[0] = 9; /* PROCESSOR_ARCHITECTURE_AMD64 */ si[1] = PAGE; si[8] = 1; si[10] = 65536; copy_to_user(a0, si, 48); return 0; }
    case W_NOOP0: return 0;
    case W_NOOP1: return 1;
    case W_PUTS: { char s[512]; s64 l = strncpy_from_user(s, a0, sizeof s - 2); if (l < 0) return -1; s[l++] = '\n'; tty_write(s, (u64)l); return l; }
    case W_PUTCHAR: { char c = (char)a0; tty_write(&c, 1); return (s64)(u8)c; }
    case W_PRINTF: return win_printf(r);
    case W_CURPROC: return -1;
    case W_CURTHREAD: return -2;
    case W_PID: case W_TID: return current->tid;
    }
    return 0;
}

/* ---- NT services ---- */
static void iosb(u64 p, s64 st, u64 info) { if (p) { u64 v[2] = {(u64)st, info}; copy_to_user(p, v, 16); } }

static s64 nt_create(struct regs *r, int open_only) {
    /* NtCreateFile(*h, access, objattr*, iosb*, alloc*, attrs, share, disposition, options, ea, ealen) / NtOpenFile(*h, access, objattr*, iosb*, share, options) */
    u64 ph = arg(r, 0), oa = arg(r, 2), io = arg(r, 3);
    u32 access = (u32)arg(r, 1), disp = open_only ? 1 : (u32)arg(r, 7);
    u64 oa_name = 0;
    if (copy_from_user(&oa_name, oa + 16, 8) || !oa_name) return ST_INVALID_PARAM;
    struct { u16 len, max; u32 pad; u64 buf; } us;
    if (copy_from_user(&us, oa_name, 16)) return ST_INVALID_PARAM;
    u16 w[200];
    int n = us.len / 2;
    if (n > 199 || copy_from_user(w, us.buf, (u64)n * 2)) return ST_INVALID_PARAM;
    char p[500];
    w2u(p, sizeof p, w, n);
    s64 h = open_path(r, p, access, disp);
    if (h < 0) { s64 st = (h == -ENOENT && disp != 1) ? ST_NAME_NOT_FOUND : nts(h); if (h == -ENOENT) st = ST_NAME_NOT_FOUND; iosb(io, st, 0); return st; }
    put_user_u64(ph, (u64)h);
    iosb(io, 0, 1); /* FILE_OPENED */
    return ST_SUCCESS;
}

s64 win_syscall(struct regs *r) {
    u32 nr = (u32)r->rax;
    if (nr >= WIN_SHIM_BASE) return shim(r, (int)nr);
    int op = NTOP_NONE;
    for (unsigned i = 0; i < sizeof nt_services / sizeof nt_services[0]; i++)
        if (nt_services[i].nr == nr) { op = nt_services[i].op; break; }
    u64 a0 = arg(r, 0), a1 = arg(r, 1), a2 = arg(r, 2), a3 = arg(r, 3);
    switch (op) {
    case NTOP_CLOSE: { int fd = h2fd(a0); if (fd < 0) return ST_INVALID_HANDLE; if (fd > 2) lxc(r, 3, (u64)fd, 0, 0, 0, 0, 0); return ST_SUCCESS; }
    case NTOP_WRITEFILE: case NTOP_READFILE: { /* (h, event, apc, apcctx, iosb, buf, len, byteoffset, key) */
        int fd = h2fd(a0);
        u64 io = arg(r, 4), buf = arg(r, 5), len = (u32)arg(r, 6);
        if (fd < 0) return ST_INVALID_HANDLE;
        s64 rc = lxc(r, op == NTOP_WRITEFILE ? 1 : 0, (u64)fd, buf, len, 0, 0, 0);
        s64 st = rc < 0 ? nts(rc) : (op == NTOP_READFILE && rc == 0 && len ? ST_EOF : ST_SUCCESS);
        iosb(io, st, rc > 0 ? (u64)rc : 0);
        return st;
    }
    case NTOP_ALLOCATEVIRTUALMEMORY: { /* (process, *base, zerobits, *size, type, protect) */
        u64 base = 0, size = 0;
        if (copy_from_user(&base, a1, 8) || copy_from_user(&size, a3, 8)) return ST_INVALID_PARAM;
        u64 sz = (size + PAGE - 1) & ~(PAGE - 1);
        u32 pr = wprot((u32)arg(r, 5));
        if (!sz) return ST_INVALID_PARAM;
        if (base && mm_find_vma(current->mm, base)) { mm_protect(current->mm, base & ~(PAGE - 1), sz, pr); }
        else {
            s64 m = lxc(r, 9, base & ~(PAGE - 1), sz, pr, MAP_PRIVATE | MAP_ANON | (base ? MAP_FIXED : 0), (u64)-1, 0);
            if (m < 0 && m > -4096) return ST_NO_MEMORY;
            base = (u64)m;
        }
        put_user_u64(a1, base); put_user_u64(a3, sz);
        return ST_SUCCESS;
    }
    case NTOP_FREEVIRTUALMEMORY: { /* (process, *base, *size, type) */
        u64 base = 0, size = 0;
        if (copy_from_user(&base, a1, 8) || copy_from_user(&size, a2, 8)) return ST_INVALID_PARAM;
        if (!(a3 & 0x8000)) return ST_SUCCESS;
        struct vma *v = mm_find_vma(current->mm, base);
        if (!v) return ST_INVALID_PARAM;
        if (!size) size = v->end - base;
        lxc(r, 11, base, size, 0, 0, 0, 0);
        return ST_SUCCESS;
    }
    case NTOP_PROTECTVIRTUALMEMORY: { /* (process, *base, *size, newprot, *oldprot) */
        u64 base = 0, size = 0, old = arg(r, 4);
        if (copy_from_user(&base, a1, 8) || copy_from_user(&size, a2, 8)) return ST_INVALID_PARAM;
        s64 rc = lxc(r, 10, base & ~(PAGE - 1), (size + PAGE - 1) & ~(PAGE - 1), wprot((u32)a3), 0, 0, 0);
        if (old) put_user_u32(old, 4);
        return nts(rc);
    }
    case NTOP_TERMINATEPROCESS: case NTOP_TERMINATETHREAD: do_exit_group((int)a1);
    case NTOP_DELAYEXECUTION: { /* (alertable, *LARGE_INTEGER): negative = relative, in 100 ns */
        s64 t = 0;
        if (copy_from_user(&t, a1, 8)) return ST_INVALID_PARAM;
        u64 us = t < 0 ? (u64)(-t) / 10 : 0;
        u64 sc = scratch(r), ts[2] = {us / 1000000, (us % 1000000) * 1000};
        copy_to_user(sc, ts, 16);
        lxc(r, 35, sc, 0, 0, 0, 0, 0);
        return ST_SUCCESS;
    }
    case NTOP_YIELDEXECUTION: lxc(r, 24, 0, 0, 0, 0, 0, 0); return ST_SUCCESS;
    case NTOP_QUERYPERFORMANCECOUNTER: if (a0) put_user_u64(a0, uptime_us() * 10); if (a1) put_user_u64(a1, 10000000); return ST_SUCCESS;
    case NTOP_QUERYSYSTEMTIME: put_user_u64(a0, realtime_us() * 10 + 116444736000000000ULL); return ST_SUCCESS;
    case NTOP_CREATEFILE: return nt_create(r, 0);
    case NTOP_OPENFILE: return nt_create(r, 1);
    case NTOP_QUERYINFORMATIONFILE: { /* (h, iosb, buf, len, class) */
        int fd = h2fd(a0);
        u32 cls = (u32)arg(r, 4);
        if (fd < 0) return ST_INVALID_HANDLE;
        if (cls == 5) { /* FileStandardInformation */
            s64 cur = lxc(r, 8, (u64)fd, 0, 1, 0, 0, 0), end = lxc(r, 8, (u64)fd, 0, 2, 0, 0, 0);
            if (cur >= 0) lxc(r, 8, (u64)fd, (u64)cur, 0, 0, 0, 0);
            if (end < 0) { end = 0; }
            u64 b[3] = {(u64)end, (u64)end, 1};
            if (a3 < 24 || copy_to_user(a2, b, 24)) return ST_INVALID_PARAM;
            iosb(a1, 0, 24);
            return ST_SUCCESS;
        }
        if (cls == 14) { s64 cur = lxc(r, 8, (u64)fd, 0, 1, 0, 0, 0); if (cur < 0) return nts(cur); put_user_u64(a2, (u64)cur); iosb(a1, 0, 8); return ST_SUCCESS; }
        return ST_NOT_IMPL;
    }
    case NTOP_SETINFORMATIONFILE: { /* (h, iosb, buf, len, class) */
        int fd = h2fd(a0);
        u32 cls = (u32)arg(r, 4);
        u64 pos = 0;
        if (fd < 0) return ST_INVALID_HANDLE;
        if (cls == 14 && !copy_from_user(&pos, a2, 8)) { s64 rc = lxc(r, 8, (u64)fd, pos, 0, 0, 0, 0); iosb(a1, nts(rc), 0); return nts(rc); }
        return ST_NOT_IMPL;
    }
    case NTOP_FLUSHBUFFERSFILE: { int fd = h2fd(a0); if (fd < 0) return ST_INVALID_HANDLE; lxc(r, 74, (u64)fd, 0, 0, 0, 0, 0); iosb(a1, 0, 0); return ST_SUCCESS; }
    default: break;
    }
    kprintf("abi: windows: NT service %u not implemented\n", nr);
    return ST_NOT_IMPL;
}
#else
int win_shim_lookup(const char *n) { (void)n; return -1; }
int win_shim_missing(void) { return -1; }
int win_shim_exit(void) { return -1; }
int win_nt_lookup(const char *n) { (void)n; return -1; }
s64 win_syscall(struct regs *r) { (void)r; return -ENOSYS; }
#endif
