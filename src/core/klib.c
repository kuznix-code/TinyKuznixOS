/* TinyKuznixOS - tiny freestanding libc subset, serial, printf */
#include "../tk.h"

void *memcpy(void *d, const void *s, u64 n) {
    void *r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n)::"memory");
    return r;
}
void *memset(void *d, int c, u64 n) {
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}
void *memmove(void *d, const void *s, u64 n) {
    if ((u64)d <= (u64)s || (u64)d >= (u64)s + n) return memcpy(d, s, n);
    u8 *dd = (u8 *)d + n - 1;
    const u8 *ss = (const u8 *)s + n - 1;
    __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(dd), "+S"(ss), "+c"(n)::"memory");
    return d;
}
int memcmp(const void *a, const void *b, u64 n) {
    const u8 *x = a, *y = b;
    for (u64 i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}
u64 strlen(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (u8)*a - (u8)*b;
}
int strncmp(const char *a, const char *b, u64 n) {
    for (u64 i = 0; i < n; i++) {
        if (a[i] != b[i]) return (u8)a[i] - (u8)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}

void *memchr(const void *s, int c, u64 n) {
    const u8 *p = s;
    for (u64 i = 0; i < n; i++)
        if (p[i] == (u8)c) return (void *)(p + i);
    return NULL;
}
u64 strnlen(const char *s, u64 n) {
    u64 i = 0;
    while (i < n && s[i]) i++;
    return i;
}
char *strcpy(char *d, const char *s) {
    char *r = d;
    while ((*d++ = *s++)) { }
    return r;
}
char *strncpy0(char *d, const char *s, u64 n) {
    if (!n) return d;
    u64 i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return d;
}
char *strchr(const char *s, int c) {
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return NULL;
    }
}
char *strrchr(const char *s, int c) {
    const char *r = NULL;
    for (;; s++) {
        if (*s == (char)c) r = s;
        if (!*s) return (char *)r;
    }
}
char *kstrdup(const char *s) {
    u64 n = strlen(s) + 1;
    char *p = kmalloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* MSVC-ABI stack probe stub (we never use large stack frames) */
__asm__(".text\n.globl __chkstk\n__chkstk:\n\tret\n");

/* ---- serial (COM1) ---- */
static int serial_present;
void serial_init(void) {
    outb(0x3F9, 0x00);
    outb(0x3FB, 0x80);
    outb(0x3F8, 0x01);
    outb(0x3F9, 0x00);
    outb(0x3FB, 0x03);
    outb(0x3FA, 0xC7);
    outb(0x3FC, 0x0B);
    /* a real UART echoes the scratch register; a floating bus reads back 0xFF */
    outb(0x3FF, 0xA5);
    serial_present = inb(0x3FF) == 0xA5 && (inb(0x3FD) != 0xFF);
}
void serial_putc(char c) {
    for (int i = 0; i < 20000 && !(inb(0x3FD) & 0x20); i++) cpu_relax();
    outb(0x3F8, (u8)c);
}
int serial_getc(void) {
    if (!serial_present) return -1;
    if (inb(0x3FD) & 1) return inb(0x3F8);
    return -1;
}

/* ---- printf ---- */
typedef __builtin_va_list va_list;
#define va_start(a, b) __builtin_va_start(a, b)
#define va_end(a) __builtin_va_end(a)
#define va_arg(a, t) __builtin_va_arg(a, t)

static int kvsnprintf(char *buf, u64 n, const char *fmt, va_list ap) {
    u64 o = 0;
#define PUT(ch)                         \
    do {                                \
        if (o + 1 < n) buf[o] = (ch);   \
        o++;                            \
    } while (0)
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            PUT(*fmt);
            continue;
        }
        fmt++;
        int zero = 0, width = 0, lng = 0;
        if (*fmt == '0') zero = 1, fmt++;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') lng++, fmt++;
        char tmp[24];
        int tl = 0;
        const char *s = NULL;
        if (*fmt == 's') {
            s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) PUT(*s++);
            continue;
        } else if (*fmt == 'c') {
            PUT((char)va_arg(ap, int));
            continue;
        } else if (*fmt == '%') {
            PUT('%');
            continue;
        } else if (*fmt == 'd' || *fmt == 'u' || *fmt == 'x' || *fmt == 'p') {
            u64 v;
            int neg = 0, base = (*fmt == 'x' || *fmt == 'p') ? 16 : 10;
            if (*fmt == 'p') lng = 2;
            if (*fmt == 'd') {
                s64 sv = lng ? va_arg(ap, s64) : (s64)va_arg(ap, int);
                if (sv < 0) neg = 1, v = (u64)(-sv);
                else v = (u64)sv;
            } else {
                v = lng ? va_arg(ap, u64) : (u64)va_arg(ap, u32);
            }
            if (v == 0) tmp[tl++] = '0';
            while (v) {
                tmp[tl++] = "0123456789abcdef"[v % base];
                v /= base;
            }
            if (neg) tmp[tl++] = '-';
            for (int i = tl; i < width; i++) PUT(zero ? '0' : ' ');
            while (tl) PUT(tmp[--tl]);
        }
    }
    if (n) buf[o < n ? o : n - 1] = 0;
    return (int)o;
#undef PUT
}

int ksnprintf(char *buf, u64 n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

void kprintf(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    for (char *p = b; *p; p++) serial_putc(*p);
}

void klog(const char *fmt, ...) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    int n = 0;
    for (char *p = b; *p; p++, n++) serial_putc(*p);
    term_write_nl(b, n);
}

void panic(const char *msg) {
    kprintf("\nKERNEL PANIC: %s\n", msg);
    term_write_nl("\x1b[31m\nKERNEL PANIC: ", 20);
    term_write_nl(msg, (int)strlen(msg));
    term_write_nl("\x1b[0m\n", 5);
    tk_halt();
    for (;;) __asm__ volatile("hlt");
}

void boot_ok(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    klog("[ \x1b[92m OK \x1b[0m ] %s\n", b);
}
void boot_warn(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    klog("[\x1b[93mWARN\x1b[0m ] %s\n", b);
}
