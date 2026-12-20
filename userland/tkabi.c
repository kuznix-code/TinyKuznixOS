/* tkabi - run a program under a foreign syscall ABI, or list the ABIs this kernel was built with.
 *   tkabi --list
 *   tkabi ABI PROGRAM [ARGS...]     ABI = freebsd | openbsd | netbsd | darwin | windows | zircon
 * Needed only for binaries that carry no ABI marker (a static ELF built for FreeBSD/OpenBSD/NetBSD/Zircon normally has one:
 * EI_OSABI or a PT_NOTE vendor note; PE and Mach-O files are recognised by their magic).  Uses TinyKuznixOS syscalls 1040 / 1041. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
static const char *const names[] = {"linux", "freebsd", "openbsd", "netbsd", "darwin", "windows", "zircon"};
#define NABI 7
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--list")) {
        for (int i = 0; i < NABI; i++) {
            long old = syscall(1041);
            long rc = i ? syscall(1040, i) : 0;
            syscall(1040, 0);
            (void)old;
            printf("%-8s %s\n", names[i], rc == 0 ? "built in" : "not built in");
        }
        return 0;
    }
    if (argc < 3) { fprintf(stderr, "usage: tkabi --list | tkabi ABI PROGRAM [ARGS...]\n"); return 2; }
    int abi = -1;
    for (int i = 1; i < NABI; i++) if (!strcmp(argv[1], names[i])) abi = i;
    if (abi < 0) { fprintf(stderr, "tkabi: unknown ABI '%s'\n", argv[1]); return 2; }
    if (syscall(1040, abi) != 0) { fprintf(stderr, "tkabi: %s support is not built into this kernel (menuconfig: Foreign syscall ABIs)\n", argv[1]); return 1; }
    execv(argv[2], argv + 2);
    perror(argv[2]);
    return 127;
}
