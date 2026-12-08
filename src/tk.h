/* TinyKuznixOS - common kernel header */
#pragma once

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef signed char s8;
typedef short s16;
typedef int s32;
typedef long long s64;
#define NULL ((void *)0)

#define TK_NAME "TinyKuznixOS"
#define TK_VERSION "0.1.0"

/* user address window: one shared address space, demand-paged 4K pages from the frame pool.
 * 0x200000..0x1000000  ELF image + brk heap
 * 0x1000000            ELF interpreter (musl ld.so) base
 * 0x1100000..0x1E00000 mmap area
 * 0x1E00000..0x1F00000 stack (grows down from USER_STACK_TOP) */
#define USER_LO 0x200000ULL
#define USER_HI 0x2000000ULL
#define USER_BRK_LIMIT 0x1000000ULL
#define USER_INTERP_BASE 0x1000000ULL
#define USER_MMAP_LO 0x1100000ULL
#define USER_MMAP_HI 0x1E00000ULL
#define USER_STACK_TOP 0x1F00000ULL

struct bootinfo {
    u64 fb_base;
    u32 fb_w, fb_h, fb_stride; /* stride in pixels */
    int fb_bgr;
    u64 ram_bytes;
    u8 *initrd;
    u64 initrd_size;
    u64 pool_base, pool_pages;
    u64 tsc_per_ms;
    void *rt; /* EFI runtime services */
    u64 image_base, image_size;
};

/* ---- port io / cpu helpers ---- */
static inline void outb(u16 p, u8 v) { __asm__ volatile("outb %0,%1" ::"a"(v), "Nd"(p)); }
static inline u8 inb(u16 p) {
    u8 v;
    __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p));
    return v;
}
static inline u64 rdtsc(void) {
    u32 lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((u64)hi << 32) | lo;
}
static inline void wrmsr(u32 msr, u64 v) { __asm__ volatile("wrmsr" ::"c"(msr), "a"((u32)v), "d"((u32)(v >> 32))); }
static inline u64 rdmsr(u32 msr) {
    u32 lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((u64)hi << 32) | lo;
}
static inline void cpu_relax(void) { __asm__ volatile("pause"); }

/* ---- klib.c ---- */
void *memcpy(void *d, const void *s, u64 n);
void *memmove(void *d, const void *s, u64 n);
void *memset(void *d, int c, u64 n);
int memcmp(const void *a, const void *b, u64 n);
u64 strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, u64 n);
int ksnprintf(char *buf, u64 n, const char *fmt, ...);
void kprintf(const char *fmt, ...); /* serial only */
void klog(const char *fmt, ...);    /* serial + terminal */
void serial_init(void);
void serial_putc(char c);
__attribute__((noreturn)) void panic(const char *msg);

/* ---- mm.c ---- */
void mm_init(u64 base, u64 pages);
void *page_alloc(void); /* zeroed 4K frame */
void page_free(void *p);
u64 mm_free_pages(void);
u64 mm_total_pages(void);
void vm_init(struct bootinfo *bi);
int vm_map_user(u64 va);             /* map one 4K user page (zeroed) */
void vm_unmap_all_user(void);
void vm_unmap_range(u64 lo, u64 hi);
int vm_is_mapped(u64 va);
u64 vm_user_pages(void);
void tk_poweroff(int reboot);

/* ---- cpu.c (x86_64) ---- */
void cpu_init(void);
extern u64 tk_kstack_top, tk_user_rsp, tk_kctx_rsp, tk_exit_code;
u64 tk_run_user(u64 entry, u64 usp);
__attribute__((noreturn)) void tk_exit_to_kernel(void);
void tk_halt(void);

/* ---- input.c ---- */
void input_init(void);
void input_poll(void);
int kbd_getc(void); /* -1 if none */

/* ---- gfx.c / gui ---- */
void gfx_blit(int x, int y, int w, int h, const u32 *src);
void gfx_info(u32 *w, u32 *h);
void gui_init(struct bootinfo *bi, int gui);
void term_write(const char *s, int n);
void gui_idle(void);
void gui_refresh(void);
void gui_mouse(int dx, int dy, int buttons);
void term_size(int *cols, int *rows);

/* ---- tar.c ---- */
void tar_init(const u8 *base, u64 size);
/* returns 0 on success; *isdir set for directories */
int tar_lookup(const char *path, const u8 **data, u64 *size, int *isdir);
/* iterate directory entries: returns 0 and fills name/isdir for index idx, -1 at end */
int tar_readdir(const char *dir, u64 idx, char *name, int *isdir);

/* ---- elf.c / syscalls.c ---- */
int elf_exec(const char *path, int argc, const char *const *argv, const char *const *envp, u64 *entry, u64 *sp);
extern u64 u_brk_start, u_brk_cur, u_mmap_next;
void tk_syscall_c(void *regs);
u64 uptime_ms(void);
u64 realtime_sec(void);
void sys_init(struct bootinfo *bi);
extern struct bootinfo *g_bi;
