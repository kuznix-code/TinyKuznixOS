/* TinyKuznixOS userland mini-lib: raw Linux x86_64 syscalls, no libc */
#pragma once
typedef unsigned long u64; typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8; typedef long s64;
static inline long sc(long n, long a, long b, long c, long d, long e, long f) {
    long r; register long r10 __asm__("r10") = d; register long r8 __asm__("r8") = e; register long r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return r;
}
#define sc1(n,a) sc(n,(long)(a),0,0,0,0,0)
#define sc2(n,a,b) sc(n,(long)(a),(long)(b),0,0,0,0)
#define sc3(n,a,b,c) sc(n,(long)(a),(long)(b),(long)(c),0,0,0)
static inline u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static inline int scmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (u8)*a - (u8)*b; }
static inline void wr(int fd, const char *s, u64 n) { sc3(1, fd, s, n); }
static inline void puts_(const char *s) { wr(1, s, slen(s)); }
static inline void putu(u64 v) { char b[24]; int i = 24; if (!v) b[--i] = '0'; while (v) { b[--i] = '0' + v % 10; v /= 10; } wr(1, b + i, 24 - i); }
static inline __attribute__((noreturn)) void quit(int c) { sc1(231, c); for (;;); }
