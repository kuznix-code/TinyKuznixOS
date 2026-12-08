/* tksh - tiny shell for TinyKuznixOS (single-tasking: external commands replace the shell; the kernel restarts it) */
#include "ulib.h"

static char line[256], *argv_[32], cwdbuf[128];

static int split(char *s) {
    int n = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == '\n') *s++ = 0;
        if (!*s) break;
        if (n < 31) argv_[n++] = s;
        while (*s && *s != ' ' && *s != '\t' && *s != '\n') s++;
    }
    argv_[n] = 0;
    return n;
}

static void cat(const char *path) {
    int fd = sc2(2, path, 0);
    if (fd < 0) { puts_("cat: cannot open "); puts_(path); puts_("\n"); return; }
    char b[512]; long n;
    while ((n = sc3(0, fd, b, sizeof b)) > 0) wr(1, b, n);
    sc1(3, fd);
}

static void ls(const char *path) {
    int fd = sc3(2, path, 0x10000, 0);
    if (fd < 0) { puts_("ls: cannot open "); puts_(path); puts_("\n"); return; }
    char b[1024]; long n;
    while ((n = sc3(217, fd, b, sizeof b)) > 0) {
        for (long o = 0; o < n;) {
            u16 rl = *(u16 *)(b + o + 16); char *nm = b + o + 19;
            if (nm[0] != '.' || (nm[1] && !(nm[1] == '.' && !nm[2]))) {
                if (b[o + 18] == 4) puts_("\x1b[94m");
                puts_(nm);
                if (b[o + 18] == 4) puts_("/\x1b[0m");
                puts_("  ");
            }
            o += rl;
        }
    }
    puts_("\n");
    sc1(3, fd);
}

static int try_exec(const char *p, char **av) {
    long r = sc3(59, p, av, 0);
    return (int)r;
}

static void run(char **av) {
    if (av[0][0] == '/' || av[0][0] == '.') {
        if (try_exec(av[0], av) == -2) { puts_(av[0]); puts_(": not found\n"); } else { puts_(av[0]); puts_(": cannot execute\n"); }
        return;
    }
    static const char *dirs[] = {"/bin/", "/usr/bin/", "/sbin/", "/usr/sbin/", 0};
    char p[160];
    for (int i = 0; dirs[i]; i++) {
        u64 k = 0;
        for (const char *d = dirs[i]; *d; d++) p[k++] = *d;
        for (const char *d = av[0]; *d && k < 150; d++) p[k++] = *d;
        p[k] = 0;
        long r = try_exec(p, av);
        if (r != -2) { puts_(av[0]); puts_(": cannot execute\n"); return; }
    }
    puts_(av[0]); puts_(": command not found\n");
}

int main(void) {
    puts_("\x1b[92mWelcome to TinyKuznixOS.\x1b[0m Type 'help'.\n");
    for (;;) {
        long l = sc1(79, 0);
        (void)l;
        sc2(79, cwdbuf, sizeof cwdbuf);
        puts_("\x1b[92mroot@tinykuznix\x1b[0m:\x1b[94m"); puts_(cwdbuf); puts_("\x1b[0m# ");
        long n = sc3(0, 0, line, sizeof line - 1);
        if (n <= 0) continue;
        line[n] = 0;
        int ac = split(line);
        if (!ac) continue;
        char *c = argv_[0];
        if (!scmp(c, "help")) {
            puts_("builtins: help echo ls cat cd pwd uname free uptime clear reboot poweroff\n"
                  "other commands are looked up in /bin, /usr/bin, /sbin (e.g. gfxdemo, hello, busybox applets)\n"
                  "note: running a program replaces the shell; it comes back when the program exits.\n");
        } else if (!scmp(c, "echo")) { for (int i = 1; i < ac; i++) { puts_(argv_[i]); puts_(i + 1 < ac ? " " : ""); } puts_("\n"); }
        else if (!scmp(c, "ls")) ls(ac > 1 ? argv_[1] : ".");
        else if (!scmp(c, "cat")) { for (int i = 1; i < ac; i++) cat(argv_[i]); }
        else if (!scmp(c, "cd")) { if (sc1(80, ac > 1 ? argv_[1] : "/") < 0) puts_("cd: no such directory\n"); }
        else if (!scmp(c, "pwd")) { puts_(cwdbuf); puts_("\n"); }
        else if (!scmp(c, "clear")) puts_("\x1b[2J\x1b[H");
        else if (!scmp(c, "uname")) { char u[390]; sc1(63, u); puts_(u); puts_(" "); puts_(u + 65 * 2); puts_(" "); puts_(u + 65 * 4); puts_("\n"); }
        else if (!scmp(c, "free")) { u64 s[14]; sc1(99, s); puts_("total "); putu(s[4] >> 10); puts_(" kB, free "); putu(s[5] >> 10); puts_(" kB\n"); }
        else if (!scmp(c, "uptime")) { u64 s[14]; sc1(99, s); puts_("up "); putu(s[0]); puts_(" s\n"); }
        else if (!scmp(c, "reboot")) sc(169, 0, 0, 0x01234567, 0, 0, 0);
        else if (!scmp(c, "poweroff") || !scmp(c, "halt")) sc(169, 0, 0, 0x4321FEDC, 0, 0, 0);
        else run(argv_);
    }
}

__attribute__((naked, noreturn)) void _start(void) {
    __asm__ volatile("xorl %ebp,%ebp\n andq $-16,%rsp\n call main\n movl %eax,%edi\n movl $231,%eax\n syscall\n");
}
