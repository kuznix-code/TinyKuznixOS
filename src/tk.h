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
/* build-time options; `make menuconfig` writes .config, the Makefile passes -DCONFIG_*=0/1 (anything unset = enabled) */
#ifndef CONFIG_FIRMWARE
#define CONFIG_FIRMWARE 1
#endif
#ifndef CONFIG_DRV_I2C_HID
#define CONFIG_DRV_I2C_HID 1
#endif
#ifndef CONFIG_DRV_E1000
#define CONFIG_DRV_E1000 1
#endif
#ifndef CONFIG_DRV_RTL8169
#define CONFIG_DRV_RTL8169 1
#endif
#ifndef CONFIG_DRV_VIRTIO_NET
#define CONFIG_DRV_VIRTIO_NET 1
#endif
#ifndef CONFIG_DRV_USB
#define CONFIG_DRV_USB 1
#endif
#ifndef CONFIG_DRV_USB_NET
#define CONFIG_DRV_USB_NET 1
#endif
#ifndef CONFIG_DRV_BLK
#define CONFIG_DRV_BLK 1
#endif
#ifndef CONFIG_DESK_BFDI_THEME
#define CONFIG_DESK_BFDI_THEME 1
#endif
#ifndef CONFIG_ABI_BSD
#define CONFIG_ABI_BSD 1 /* FreeBSD / OpenBSD / NetBSD syscall ABIs (src/core/abi.c) */
#endif
#ifndef CONFIG_ABI_DARWIN
#define CONFIG_ABI_DARWIN 1 /* Darwin (macOS) BSD + Mach trap ABI, Mach-O loader */
#endif
#ifndef CONFIG_ABI_WINDOWS
#define CONFIG_ABI_WINDOWS 1 /* Windows NT services + a Win32 import shim, PE loader (src/core/abi_win.c) */
#endif
#ifndef CONFIG_ABI_ZIRCON
#define CONFIG_ABI_ZIRCON 1 /* Zircon (Fuchsia) syscalls, TinyKuznixOS numbering */
#endif
#define TK_VERSION "0.2.0.beta5"

/* TK_DESKTOP=0 (server builds) compiles every desktop feature out: window, bar, mouse cursor, pointer input, blit */
#ifndef TK_DESKTOP
#define TK_DESKTOP 1
#endif

/* ---- errno (Linux values) ---- */
#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EIO 5
#define ENXIO 6
#define E2BIG 7
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define EXDEV 18
#define ENODEV 19
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define ENFILE 23
#define EMFILE 24
#define ENOTTY 25
#define EFBIG 27
#define ENOSPC 28
#define ESPIPE 29
#define EROFS 30
#define EMLINK 31
#define EPIPE 32
#define EDOM 33
#define ERANGE 34
#define EDEADLK 35
#define ENAMETOOLONG 36
#define ENODATA 61
#define ENOSYS 38
#define ENOTEMPTY 39
#define ELOOP 40
#define ENOTSOCK 88
#define EPROTONOSUPPORT 93
#define EOPNOTSUPP 95
#define EAFNOSUPPORT 97
#define EADDRNOTAVAIL 99
#define ENETUNREACH 101
#define ECONNRESET 104
#define EISCONN 106
#define EMSGSIZE 90
#define EDESTADDRREQ 89
#define EALREADY 114
#define EINPROGRESS 115
#define EADDRINUSE 98
#define ENOTCONN 107
#define ETIMEDOUT 110
#define ECONNREFUSED 111
#define ERESTARTSYS 512 /* internal: syscall interrupted by a signal, restart if SA_RESTART */

/* ---- user address space layout ----
 * low window (ET_EXEC images + their brk): physical RAM here is never used by the kernel, so the identity map has a hole.
 * high region (PML4 slot 1): PIE images, ld.so, mmap, stacks - private page tables per process, up to 512 GiB. */
#define ULOW_LO 0x200000ULL
#define ULOW_HI 0x2000000ULL
#define USER_LO ULOW_LO
#define USER_HI ULOW_HI
#define UHI_LO 0x8000000000ULL
#define UHI_HI 0x10000000000ULL
#define UEXE_PIE 0x8000400000ULL
#define UINTERP 0x8040000000ULL
#define UMMAP_LO 0x8100000000ULL
#define UMMAP_HI 0x8F00000000ULL
#define USTACK_TOP 0x8FFFFFF000ULL
#define USTACK_SIZE (8ULL << 20)

#define BI_MAXREG 48
struct bootinfo {
    u64 fb_base;
    u32 fb_w, fb_h, fb_stride; /* stride in pixels */
    int fb_bgr;
    u64 ram_bytes;             /* all RAM the firmware reported as usable */
    u8 *initrd;
    u64 initrd_size;
    u64 pool_base, pool_pages; /* main frame-pool region (the kernel heap lives at its start) */
    u64 tsc_per_ms;
    void *rt; /* EFI runtime services */
    u64 image_base, image_size;
    u32 nreg;                  /* extra free-RAM regions, handed to the frame allocator by main() */
    struct { u64 base, pages; } reg[BI_MAXREG];
    u32 boot_bios;             /* 1 = legacy BIOS boot (GRUB/multiboot2), 0 = UEFI */
    char cmdline[256];         /* kernel command line (BIOS boot only) */
};
extern struct bootinfo *g_bi;

/* ---- port io / cpu helpers ---- */
static inline void outb(u16 p, u8 v) { __asm__ volatile("outb %0,%1" ::"a"(v), "Nd"(p)); }
static inline u8 inb(u16 p) {
    u8 v;
    __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p));
    return v;
}
static inline void outw(u16 p, u16 v) { __asm__ volatile("outw %0,%1" ::"a"(v), "Nd"(p)); }
static inline u16 inw(u16 p) { u16 v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void outl(u16 p, u32 v) { __asm__ volatile("outl %0,%1" ::"a"(v), "Nd"(p)); }
static inline u32 inl(u16 p) {
    u32 v;
    __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p));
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
static inline void irq_off(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void irq_on(void) { __asm__ volatile("sti" ::: "memory"); }
static inline u64 read_cr3(void) {
    u64 v;
    __asm__ volatile("mov %%cr3,%0" : "=r"(v));
    return v;
}
static inline void write_cr3(u64 v) { __asm__ volatile("mov %0,%%cr3" ::"r"(v) : "memory"); }
static inline void invlpg(u64 va) { __asm__ volatile("invlpg (%0)" ::"r"(va) : "memory"); }

/* ---- klib.c ---- */
void *memcpy(void *d, const void *s, u64 n);
void *memmove(void *d, const void *s, u64 n);
void *memset(void *d, int c, u64 n);
int memcmp(const void *a, const void *b, u64 n);
void *memchr(const void *s, int c, u64 n);
u64 strlen(const char *s);
u64 strnlen(const char *s, u64 n);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, u64 n);
char *strcpy(char *d, const char *s);
char *strncpy0(char *d, const char *s, u64 n); /* always NUL-terminates, copies at most n-1 */
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *kstrdup(const char *s);
int ksnprintf(char *buf, u64 n, const char *fmt, ...);
void kprintf(const char *fmt, ...); /* serial only */
void klog(const char *fmt, ...);    /* serial + terminal */
void serial_init(void);
void serial_putc(char c);
int serial_getc(void); /* -1 if none */
__attribute__((noreturn)) void panic(const char *msg);
void boot_ok(const char *fmt, ...);   /* "[  OK  ] ..." boot progress line */
void boot_warn(const char *fmt, ...); /* "[ WARN ] ..." */

/* ---- mm.c: frame pool, kernel heap, per-process address spaces ---- */
#define PAGE 4096ULL
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_SHARED 1
#define MAP_DEVFB 0x40000000u /* vma flag: framebuffer pages */
#define MAP_PRIVATE 2
#define MAP_FIXED 0x10
#define MAP_ANON 0x20
#define MAP_GROWSDOWN 0x100
#define MAP_NORESERVE 0x4000
#define MAP_FIXED_NOREPLACE 0x100000
#define VM_BRK 0x1000000
#define VM_STACK 0x2000000

struct inode;
struct vma {
    u64 start, end;
    u32 prot, flags;
    struct inode *ino; /* file backing (NULL = anonymous) */
    u64 off;           /* file offset of start (page aligned) */
    u64 fsz;           /* bytes of file data starting at `start`; the rest of the mapping is zero-filled */
};
struct mm {
    int refs;
    u64 *pml4, *pdpt0, *pd0, *hi_pdpt;
    struct vma *vmas;
    int nvma, cap;
    u64 brk_start, brk, brk_limit;
    u64 rss; /* resident pages */
};
extern u64 kernel_cr3;

void mm_init(u64 base, u64 pages);
void mm_add_region(u64 base, u64 pages);
void *page_alloc_contig(u64 n);
u64 mem_total_bytes(void); /* RAM the machine has (usable per firmware) */
u64 mem_used_bytes(void);  /* RAM really in use by the OS: allocated frames + heap + kernel/initrd images */
u64 mem_free_bytes(void);  /* RAM the kernel can still hand out (free frames + free kernel heap) */
void *page_alloc(void); /* zeroed 4K frame */
void page_free(void *p);
u64 mm_free_pages(void);
u64 mm_total_pages(void);
void *kmalloc(u64 n);
void *kzalloc(u64 n);
void kfree(void *p);
void *krealloc(void *p, u64 n);
u64 kheap_free(void);
u64 kheap_total(void);

void vm_init(struct bootinfo *bi);
struct mm *mm_new(void);
struct mm *mm_fork(struct mm *old);
struct mm *mm_get(struct mm *m);
void mm_put(struct mm *m);
void mm_activate(struct mm *m);
int mm_map(struct mm *m, u64 addr, u64 len, u32 prot, u32 flags, struct inode *ino, u64 off, u64 fsz, u64 *out);
int mm_unmap(struct mm *m, u64 addr, u64 len);
int mm_protect(struct mm *m, u64 addr, u64 len, u32 prot);
u64 mm_brk(struct mm *m, u64 newbrk);
int mm_fault(struct mm *m, u64 va, u32 err);
struct vma *mm_find_vma(struct mm *m, u64 va);
void mm_sync(struct mm *m, u64 lo, u64 hi); /* write MAP_SHARED file pages back to their file */
void *mm_kptr(struct mm *m, u64 va, int write); /* kernel pointer to a byte of user memory in mm m (NULL = EFAULT) */
int mm_range_ok(struct mm *m, u64 va, u64 len, int write);
u64 mm_user_pages(struct mm *m);
void tk_poweroff(int reboot);
void mm_zap(struct mm *m, u64 lo, u64 hi); /* drop resident pages in a range but keep the mappings */

/* user memory access (current task's address space) */
int uaccess_ok(u64 p, u64 n, int write);
int copy_from_user(void *dst, u64 usrc, u64 n);
int copy_to_user(u64 udst, const void *src, u64 n);
s64 strncpy_from_user(char *dst, u64 usrc, u64 max); /* returns length or -EFAULT / -ENAMETOOLONG */
#define put_user_u32(p, v) ({ u32 _v = (v); copy_to_user((p), &_v, 4); })
#define put_user_u64(p, v) ({ u64 _v = (v); copy_to_user((p), &_v, 8); })

/* ---- cpu.c (x86_64) ---- */
struct regs { /* user register frame built by syscall entry (lowest address first) */
    u64 r15, r14, r13, r12, rbx, rbp, r9, r8, r10, rdx, rsi, rdi, rax, rcx /*rip*/, r11 /*rflags*/, rsp;
};
#define TK_FXSZ 1024
struct exc_regs {
    u64 r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rbx, rdx, rcx, rax;
    u64 vec, err, rip, cs, rflags, rsp, ss;
};
extern u64 tk_kstack_top, tk_user_rsp;
extern volatile int tk_in_syscall;
void cpu_init(void);
void tk_ctx_switch(u64 *old_ksp, u64 new_ksp);
__attribute__((noreturn)) void tk_ret_user(struct regs *r);
void tk_ret_user_entry(void);
void tss_set_rsp0(u64 top);
void tk_halt(void);
void fx_save(void *area);
void fxs_save(void *area);    /* legacy 512-byte FXSAVE image (signal frames) */
void fxs_restore(const void *area);
void fx_restore(const void *area);
void fx_init(void *area);
int timer_init(u64 tsc_per_ms); /* LAPIC periodic tick; 0 on failure */
extern volatile u64 tk_ticks;
extern int tk_have_ticks;
#define HZ 250

/* ---- input.c / usb ---- */
void input_init(void);
void input_poll(void);
int input_has_ps2(void);
void usb_init(void);
void usb_poll(void);
int wifi_status(char *out, int n);
void pci_init(void);
void net_init(void);
void net_poll(void);
s64 net_info_syscall(u64 uptr);
void vm_map_mmio(u64 base, u64 size);
u32 pci_read32(int bus, int dev, int fn, int off);
void pci_write32(int bus, int dev, int fn, int off, u32 v);
void kbd_push_key(int c);                      /* ASCII / escape-sequence bytes (called by PS/2 and USB drivers) */
void ptr_event(int dx, int dy, int wheel, int buttons); /* relative pointer */
void ptr_abs_event(int x, int y, int maxx, int maxy, int buttons); /* absolute pointer (touch/tablet) */
void poll_devices(void);
/* optional firmware loader (src/core/firmware.c): 0 = ok, data is kmalloc'd; free with fw_release() */
int fw_request(const char *name, const u8 **data, u64 *len);
void fw_release(const u8 *data);
s64 fb_ioctl(u64 req, u64 arg);
u64 fb_phys(void);
u64 fb_bytes(void);
int evdev_grabbed(void);
void evdev_open(void);
void evdev_close(void);
void evdev_key(u8 sc, int ext, int release);
void evdev_ptr(int dx, int dy, int wheel, int buttons);
struct file;
s64 evdev_read(struct file *f, void *buf, u64 n);
int evdev_poll(void);
s64 evdev_ioctl(u64 req, u64 arg);
void hda_init(void);
int hda_present(void);
void hda_poll(void);
int hda_busy(void);
s64 hda_play(const u8 *data, u64 len, u32 rate, u32 ch);
void i2c_hid_init(u64 tsc_per_ms);
void i2c_hid_poll(void);

/* ---- gfx.c / gui ---- */
int gfx_set_wallpaper(int w, int h, const u32 *px);
int gfx_set_theme(int t);
void gfx_info(u32 *w, u32 *h);
void gui_init(struct bootinfo *bi, int gui);
void term_write(const char *s, int n);
void term_write_nl(const char *s, int n); /* LF -> CR LF */
void gui_idle(void);
void term_size(int *cols, int *rows);
#if TK_DESKTOP
void gfx_blit(int x, int y, int w, int h, const u32 *src);
int gui_pending(void);
void gui_start(void); /* desktop mode: leave the boot console and bring up the desktop (once init reached its target) */
void gui_refresh(void);
int gui_menu_set(const char *buf, int len);
int gui_menu_poll(void);
void gui_hold_set(int on);
void gui_wheel(int d);
int gui_win_create(int w, int h, const char *title, int owner, int flags);
int gui_win_present(int id, u64 ubuf, int y0, int y1, int owner);
int gui_win_event(int id, u64 uout, int owner);
int gui_win_size(int id, int owner);
void gui_win_close(int id);
void gui_win_cleanup(int owner);
int gui_key_hook(int c);
void gui_mouse(int dx, int dy, int buttons);
void gui_mouse_abs(int x, int y, int buttons);
int gui_enabled(void);
#else
static inline int gui_pending(void) { return 0; }
static inline void gui_start(void) {}
static inline void gui_refresh(void) {}
static inline void gui_hold_set(int on) { (void)on; }
static inline void gui_wheel(int d) { (void)d; }
static inline void gui_win_cleanup(int owner) { (void)owner; }
static inline int gui_key_hook(int c) { (void)c; return 0; }
static inline void gui_mouse(int dx, int dy, int buttons) { (void)dx; (void)dy; (void)buttons; }
static inline void gui_mouse_abs(int x, int y, int buttons) { (void)x; (void)y; (void)buttons; }
static inline int gui_enabled(void) { return 0; }
#endif
int tty_getc_nb(void);

/* ---- vfs ---- */
#define S_IFMT 0170000
#define S_IFSOCK 0140000
#define S_IFLNK 0120000
#define S_IFREG 0100000
#define S_IFBLK 0060000
#define S_IFDIR 0040000
#define S_IFCHR 0020000
#define S_IFIFO 0010000
#define O_ACCMODE 3
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define O_CREAT 0100
#define O_EXCL 0200
#define O_NOCTTY 0400
#define O_TRUNC 01000
#define O_APPEND 02000
#define O_NONBLOCK 04000
#define O_DIRECTORY 0200000
#define O_NOFOLLOW 0400000
#define O_CLOEXEC 02000000
#define O_PATH 010000000
#define AT_FDCWD (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR 0x200
#define AT_SYMLINK_FOLLOW 0x400
#define AT_EMPTY_PATH 0x1000

enum { IK_RAM, IK_DEVNULL, IK_DEVZERO, IK_DEVFULL, IK_DEVRANDOM, IK_DEVTTY, IK_FIFO, IK_PROC, IK_PROCDIR, IK_SYSDIR, IK_BLK, IK_DEVFB, IK_DEVEVENT };
#define INO_TRANSIENT 1
struct dent {
    struct dent *next;
    struct inode *ino;
    char name[1];
};
struct inode {
    u64 ino;
    u32 mode, uid, gid, nlink;
    u64 size;
    s64 atime, mtime, ctime;
    int refs;
    u32 flags;
    u32 rdev;
    int kind;
    /* regular file data: either `ext` (read-only bytes inside the initrd) or an array of owned pages */
    const u8 *ext;
    u8 **pg;
    u64 npg;
    /* directory */
    struct dent *kids;
    struct inode *parent;
    /* symlink */
    char *link;
    /* fifo */
    struct pipe *pipe;
    /* procfs: object kind and pid/aux */
    int pk;
    int pid;
};
struct pipe {
    u8 *buf;
    u32 head, tail, cap; /* ring, cap power of two */
    int readers, writers;
};

enum { FT_INODE, FT_PIPE_R, FT_PIPE_W, FT_TTY, FT_EPOLL, FT_EVENTFD, FT_TIMERFD, FT_SOCK, FT_NULL, FT_NET };
struct file {
    int refs;
    int type;
    u32 flags;
    u64 pos;
    struct inode *ino;
    struct pipe *pipe;
    char *buf; /* snapshot for procfs files / eventfd counter etc. */
    u64 blen;
    u64 val;
    void *priv;
    struct file *peer; /* socketpair peer */
    u32 dpos;          /* directory read position (entry index) */
};
#define NFD 256
struct files {
    int refs;
    struct file *fd[NFD];
    u8 cloexec[NFD];
};

#define RAMDISK_PAGES 32768ULL /* default RAM disk: 128 MiB (the live medium).  An installed system raises it to its partition, see ramdisk_set_mib() */
extern u64 ramdisk_pages;
void ramdisk_set_mib(u64 mib);
void ramdisk_stat(u64 *total, u64 *avail, u64 *used);
void vfs_init(const u8 *initrd, u64 size);
struct inode *vfs_root(void);
struct inode *iget(struct inode *i);
void iput(struct inode *i);
int vfs_lookup(struct inode *cwd, const char *path, int follow, struct inode **out);
int vfs_lookup_parent(struct inode *cwd, const char *path, struct inode **dir, char *name);
struct inode *vfs_new_inode(u32 mode);
int vfs_link_child(struct inode *dir, const char *name, struct inode *ino);
int vfs_unlink_child(struct inode *dir, const char *name);
struct inode *vfs_find_child(struct inode *dir, const char *name);
int vfs_mkdir(struct inode *cwd, const char *path, u32 mode);
int ino_read(struct inode *i, u64 off, void *buf, u64 n);
s64 ino_write(struct inode *i, u64 off, const void *buf, u64 n);
int ino_truncate(struct inode *i, u64 size);
int vfs_path_of(struct inode *i, char *buf, int max);
void vfs_stat(struct inode *i, u64 *st);
struct inode *vfs_mkdev(const char *path, u32 mode, int kind, u32 rdev);

/* ---- block devices (drivers/blk.c) ---- */
int pci_map_bar_low(int b, int d, int f, int bar, u64 size, u64 fallback, u64 *base_out);
void blk_init(void);
int blk_count(void);
int blk_info(int i, char *name, u64 *bytes, u32 *ssz, int *ro);
s64 blk_rw(struct inode *ino, u64 pos, void *buf, u64 n, int wr);
u64 blk_size_of(struct inode *ino);
u32 blk_ssz_of(struct inode *ino);
int blk_flush(struct inode *ino);
void blk_flush_all(void);
int vfs_readdir(struct inode *dir, u64 idx, char *name, u64 *ino, int *type);
int procfs_lookup(struct inode *dir, const char *name, struct inode **out);
int procfs_gen(struct inode *i, char **buf, u64 *len);
int procfs_readdir(struct inode *dir, u64 idx, char *name, u64 *ino, int *type);
s64 vfs_readlink(struct inode *i, char *buf, u64 n);

struct file *file_new(int type, u32 flags);
s64 unix_socket(u64 type, int nb, int cl);
int unix_is(struct file *f);
s64 unix_bind(struct file *f, u64 uaddr, u64 len);
s64 unix_listen(struct file *f);
s64 unix_connect(struct file *f, u64 uaddr, u64 len);
s64 unix_accept(struct file *f, int flags4, int *cl);
int unix_pending(struct file *f);
s64 unix_name(struct file *f, u64 uaddr, u64 ulen, int peer);
void unix_release(struct file *f);
struct file *file_get(struct file *f);
void file_put(struct file *f);
s64 file_read(struct file *f, void *kbuf, u64 n);   /* kernel buffer; may block (returns -ERESTARTSYS on signal) */
s64 file_write(struct file *f, const void *kbuf, u64 n);
int file_poll(struct file *f, int events);
struct pipe *pipe_new(void);
void pipe_free(struct pipe *p);

/* tty */
void tty_init(void);
void tty_input(int c);
s64 tty_read(struct file *f, char *kbuf, u64 n);
s64 tty_write(const char *kbuf, u64 n);
s64 tty_ioctl(u64 req, u64 arg);
int tty_poll(int events);
void tty_set_fg(int pgrp);
void tty_hangup(void);
int tty_fg(void);
void tty_set_sid(int sid);

/* tar */
void tar_init(const u8 *base, u64 size);
int tar_next(u64 *off, char *name, char *link, const u8 **data, u64 *size, char *type, u32 *mode, u32 *rdevmaj, u32 *rdevmin);

/* ---- sched.c ---- */
#define NTASK 256
enum { TS_FREE, TS_RUN, TS_SLEEP, TS_STOP, TS_ZOMBIE };
#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGBUS 7
#define SIGFPE 8
#define SIGKILL 9
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define SIGTSTP 20
#define SIGTTIN 21
#define SIGTTOU 22
#define SIGURG 23
#define SIGWINCH 28
#define SIGSYS 31
#define NSIG 64
#define SA_NOCLDSTOP 1
#define SA_NOCLDWAIT 2
#define SA_SIGINFO 4
#define SA_ONSTACK 0x08000000
#define SA_RESTART 0x10000000
#define SA_NODEFER 0x40000000
#define SA_RESETHAND 0x80000000
#define SA_RESTORER 0x04000000
#define SIG_DFL 0ULL
#define SIG_IGN 1ULL

struct ksigaction { u64 handler, flags, restorer, mask; };
struct sighand {
    int refs;
    struct ksigaction act[NSIG + 1];
};
struct fsctx {
    int refs;
    struct inode *cwd;
    u32 umask;
};
struct task {
    int tid, tgid, ppid, pgid, sid;
    int state;
    int exit_status;   /* wait()-style status once ZOMBIE */
    int exit_signal;   /* signal sent to parent on exit */
    u32 flags;
    struct mm *mm;
    struct files *files;
    struct fsctx *fs;
    struct sighand *sh;
    u64 ksp;
    u8 *kstack;
    u64 fsbase;
    u64 sigpending, sigblocked, sigsaved;
    u64 altstack_sp, altstack_size;
    u32 altstack_flags;
    void *chan;
    u64 wake_at; /* uptime_ms deadline, 0 = none */
    int woke_by_timeout;
    u64 clear_tid, set_tid;
    u64 fut_addr;
    struct mm *fut_mm;
    int sys_nr;
    u64 alarm_at, itimer_interval;
    u64 start_ms;
    u64 utime, stime; /* ticks */
    u32 uid, gid, euid, egid, suid, sgid;
    int nice;
    char comm[16];
    char exe[160];
    char cmdline[256];
    int cmdlen;
    int stop_sig, stop_reported, cont_reported;
    struct task *vfork_parent;
    int vfork_wait;
    u64 rlim_nofile;
    u8 abi;           /* ABI_* personality: which syscall ABI this process speaks (src/core/abi.h); 0 = Linux */
    u8 abi_hint;      /* ABI_* requested for the next execve of a binary without an ABI marker (tkabi, syscall 1040) */
    u64 abi_a[8];     /* per-ABI scratch: windows = command line, image base, heap, last error */
    u8 fx[TK_FXSZ] __attribute__((aligned(64))); /* XSAVE area (x87+SSE+AVX), or FXSAVE format without XSAVE */
};
#define TF_AUTOREAP 1
#define TF_EXITING 2
#define TF_KTHREAD 4
#define TF_SIGSUSP 8
extern struct task tasks[NTASK];
extern struct task *current;

void sched_init(void);
void schedule(void);
void sched_tick(struct exc_regs *r);
struct task *task_by_tid(int tid);
s64 do_clone(u64 flags, u64 stack, u64 ptid, u64 ctid, u64 tls, struct regs *r);
__attribute__((noreturn)) void do_exit(int status);
__attribute__((noreturn)) void do_exit_group(int status);
int do_execve(const char *path, int argc, char **argv, int envc, char **envp, struct regs *r);
s64 do_wait4(int pid, u64 status, int options, u64 rusage);
s64 do_wait_core(int pid, int *status, int options, int *outpid);
int send_signal(struct task *t, int sig);
int kill_pgrp(int pgrp, int sig);
int kill_task_group(int tgid, int sig);
int signal_pending(struct task *t); /* deliverable signal queued? */
void do_signals(struct regs *r);
void sig_from_exc(struct exc_regs *r, int sig);
s64 sys_rt_sigreturn(struct regs *r);
void sleep_on(void *chan);
int sleep_timeout(void *chan, u64 ms); /* returns 1 on timeout */
void wake_chan(void *chan);
void wake_task(struct task *t);
extern char io_event;      /* broadcast channel for poll/select/epoll waiters */
extern char child_event;   /* broadcast channel for wait4 */
u64 uptime_ms(void);
u64 uptime_us(void);
u64 realtime_us(void);
u64 realtime_sec(void);
void set_realtime(u64 sec);
void sys_init(struct bootinfo *bi);
u64 tk_rand(void);
void tk_syscall_c(struct regs *r);
void task_set_name(struct task *t, const char *path);
int task_count(void);
void files_put(struct files *f);
int fd_install(struct file *f, int minfd, int cloexec);
struct file *fd_get(int fd);
int stat_task_state(struct task *t);
void spawn_init(const char *path);
void reap_task(struct task *t);

/* ---- elf.c ---- */
struct exec_info {
    struct mm *mm;
    u64 entry, sp;
    char exe[160];
    int abi;          /* ABI_* of the loaded program */
    u64 abi_a[8];     /* initial task->abi_a */
    u64 rdi, rsi;     /* initial argument registers (zircon: bootstrap handle, vDSO base) */
};
void tk_iret_user(struct exc_regs *r); /* resume user mode from a full exception-style frame */
int elf_load(const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out, int depth);
