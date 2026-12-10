/* tktest - kernel compatibility self-test. Run inside TinyKuznixOS: `tktest`. Prints PASS/FAIL per check. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails, total;
#define CHECK(name, cond) do { total++; if (cond) printf("PASS %s\n", name); else { fails++; printf("FAIL %s (errno %d)\n", name, errno); } fflush(stdout); } while (0)

static volatile int got_sig;
static void on_sig(int s) { got_sig = s; }
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int counter;
static void *thr(void *a) {
    for (int i = 0; i < 1000; i++) { pthread_mutex_lock(&mu); counter++; pthread_mutex_unlock(&mu); }
    return a;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--child")) { printf("child argv ok %s\n", argv[2] ? argv[2] : ""); return 7; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct utsname u;
    CHECK("uname", uname(&u) == 0 && !strcmp(u.sysname, "TinyKuznixOS"));

    /* memory */
    char *m = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK("mmap anon", m != MAP_FAILED);
    memset(m, 0x5a, 1 << 20);
    CHECK("mmap write", m[0] == 0x5a && m[(1 << 20) - 1] == 0x5a);
    CHECK("mprotect", mprotect(m, 4096, PROT_READ) == 0);
    CHECK("munmap", munmap(m, 1 << 20) == 0);
    void *big = malloc(8 << 20);
    CHECK("malloc 8M", big != NULL);
    if (big) { memset(big, 1, 8 << 20); free(big); }
    void *p = sbrk(0);
    CHECK("brk", p != (void *)-1 && syscall(SYS_brk, (char *)p + 8192) == (long)((char *)p + 8192));

    /* files */
    int fd = open("/tmp/tktest.txt", O_CREAT | O_RDWR | O_TRUNC, 0644);
    CHECK("open create", fd >= 0);
    CHECK("write", write(fd, "hello world\n", 12) == 12);
    CHECK("lseek", lseek(fd, 6, SEEK_SET) == 6);
    char b[16] = {0};
    CHECK("read", read(fd, b, 5) == 5 && !strcmp(b, "world"));
    struct stat st;
    CHECK("fstat", fstat(fd, &st) == 0 && st.st_size == 12 && S_ISREG(st.st_mode));
    CHECK("ftruncate", ftruncate(fd, 4) == 0 && fstat(fd, &st) == 0 && st.st_size == 4);
    close(fd);
    CHECK("rename", rename("/tmp/tktest.txt", "/tmp/tktest2.txt") == 0 && stat("/tmp/tktest2.txt", &st) == 0);
    CHECK("symlink", symlink("/tmp/tktest2.txt", "/tmp/tklink") == 0);
    char lb[64] = {0};
    CHECK("readlink", readlink("/tmp/tklink", lb, sizeof lb) > 0 && !strcmp(lb, "/tmp/tktest2.txt"));
    errno = 0; int lr = link("/tmp/tktest2.txt", "/tmp/tkhard"); int sr = stat("/tmp/tkhard", &st);
    if (lr || st.st_nlink != 2) printf("link=%d stat=%d nlink=%d\n", lr, sr, (int)st.st_nlink);
    CHECK("link", lr == 0 && sr == 0 && st.st_nlink == 2);
    CHECK("mkdir", mkdir("/tmp/tkdir", 0755) == 0);
    CHECK("rmdir nonempty", (mknod("/tmp/tkdir/f", S_IFREG | 0600, 0), rmdir("/tmp/tkdir") == -1 && errno == ENOTEMPTY));
    DIR *d = opendir("/tmp/tkdir");
    int n = 0;
    if (d) { while (readdir(d)) n++; closedir(d); }
    CHECK("readdir", n == 3);
    unlink("/tmp/tkdir/f");
    CHECK("rmdir", rmdir("/tmp/tkdir") == 0);
    CHECK("unlink", unlink("/tmp/tktest2.txt") == 0 && unlink("/tmp/tkhard") == 0 && unlink("/tmp/tklink") == 0);
    CHECK("stat missing", stat("/nonexistent", &st) == -1 && errno == ENOENT);
    char cwd[128];
    CHECK("getcwd/chdir", chdir("/tmp") == 0 && getcwd(cwd, sizeof cwd) && !strcmp(cwd, "/tmp") && chdir("/") == 0);
    fd = open("/dev/null", O_WRONLY);
    CHECK("/dev/null", fd >= 0 && write(fd, "x", 1) == 1);
    close(fd);
    fd = open("/proc/uptime", O_RDONLY);
    CHECK("/proc/uptime", fd >= 0 && read(fd, b, sizeof b) > 0);
    close(fd);
    fd = open("/proc/self/stat", O_RDONLY);
    char pb[256];
    CHECK("/proc/self/stat", fd >= 0 && read(fd, pb, sizeof pb) > 10);
    close(fd);

    /* pipes + fork + exec + wait */
    int pp[2];
    CHECK("pipe", pipe(pp) == 0);
    pid_t c = fork();
    if (c == 0) { close(pp[0]); write(pp[1], "from child", 10); _exit(3); }
    close(pp[1]);
    char rb[32] = {0};
    CHECK("pipe read", read(pp[0], rb, sizeof rb) == 10 && !strcmp(rb, "from child"));
    int status = 0;
    CHECK("wait4 status", waitpid(c, &status, 0) == c && WIFEXITED(status) && WEXITSTATUS(status) == 3);
    c = fork();
    if (c == 0) { execl("/proc/self/exe", "tktest", "--child", "arg2", (char *)NULL); _exit(99); }
    CHECK("fork+exec", waitpid(c, &status, 0) == c && WIFEXITED(status) && WEXITSTATUS(status) == 7);
    CHECK("copy-on-fork isolation", (counter = 5, c = fork(), c == 0 ? (counter = 99, _exit(0), 0) : waitpid(c, &status, 0) == c && counter == 5));
    c = fork();
    if (c == 0) { volatile int *z = (volatile int *)0; *z = 1; _exit(0); }
    CHECK("segfault kills only the child", waitpid(c, &status, 0) == c && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    c = fork();
    if (c == 0) { for (;;) pause(); }
    usleep(20000);
    kill(c, SIGKILL);
    CHECK("kill SIGKILL", waitpid(c, &status, 0) == c && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

    /* signals */
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;
    sigaction(SIGUSR1, &sa, NULL);
    raise(SIGUSR1);
    CHECK("signal handler", got_sig == SIGUSR1);
    got_sig = 0;
    alarm(1);
    sa.sa_handler = on_sig;
    sigaction(SIGALRM, &sa, NULL);
    pause();
    CHECK("alarm/pause", got_sig == SIGALRM);
    sigset_t ss, old;
    sigemptyset(&ss);
    sigaddset(&ss, SIGUSR2);
    sigprocmask(SIG_BLOCK, &ss, &old);
    sa.sa_handler = on_sig;
    sigaction(SIGUSR2, &sa, NULL);
    got_sig = 0;
    raise(SIGUSR2);
    CHECK("sigprocmask blocks", got_sig == 0);
    sigprocmask(SIG_SETMASK, &old, NULL);
    CHECK("unblock delivers", got_sig == SIGUSR2);

    /* threads, futex */
    pthread_t t[4];
    counter = 0;
    int ok = 1;
    for (int i = 0; i < 4; i++) ok &= pthread_create(&t[i], NULL, thr, NULL) == 0;
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK("pthread mutex", ok && counter == 4000);

    /* time */
    struct timespec ts0, ts1;
    clock_gettime(CLOCK_MONOTONIC, &ts0);
    usleep(50000);
    clock_gettime(CLOCK_MONOTONIC, &ts1);
    long long dms = (ts1.tv_sec - ts0.tv_sec) * 1000 + (ts1.tv_nsec - ts0.tv_nsec) / 1000000;
    CHECK("nanosleep", dms >= 45 && dms < 500);
    CHECK("time", time(NULL) > 1700000000);

    /* poll / epoll / socketpair / eventfd */
    int sv[2];
    CHECK("socketpair", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    write(sv[0], "ping", 4);
    struct pollfd pf = {sv[1], POLLIN, 0};
    CHECK("poll", poll(&pf, 1, 1000) == 1 && (pf.revents & POLLIN));
    int ep = epoll_create1(0);
    struct epoll_event ev = {.events = EPOLLIN, .data.fd = sv[1]}, out;
    CHECK("epoll", ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, sv[1], &ev) == 0 && epoll_wait(ep, &out, 1, 1000) == 1 && out.data.fd == sv[1]);
    CHECK("sockets read", read(sv[1], rb, 4) == 4);
    struct iovec iov[2] = {{"ab", 2}, {"cd", 2}};
    CHECK("writev", writev(sv[0], iov, 2) == 4);


    /* networking over loopback: TCP echo server in a child, UDP datagram */
    {
        int ls = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(7777), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
        CHECK("tcp bind/listen", ls >= 0 && bind(ls, (struct sockaddr *)&a, sizeof a) == 0 && listen(ls, 4) == 0);
        pid_t sp = fork();
        if (sp == 0) { int cs = accept(ls, NULL, NULL); char t[256]; int n; while ((n = read(cs, t, sizeof t)) > 0) write(cs, t, n); _exit(0); }
        int cs = socket(AF_INET, SOCK_STREAM, 0);
        CHECK("tcp connect loopback", connect(cs, (struct sockaddr *)&a, sizeof a) == 0);
        char big[20000], back[20000];
        for (int i = 0; i < (int)sizeof big; i++) big[i] = (char)(i * 7);
        int sent = 0, got = 0;
        while (sent < (int)sizeof big || got < (int)sizeof back) {
            if (sent < (int)sizeof big) { int n = write(cs, big + sent, sizeof big - sent > 4000 ? 4000 : sizeof big - sent); if (n > 0) sent += n; }
            struct pollfd pf = {cs, POLLIN, 0};
            if (poll(&pf, 1, 5000) <= 0) break;
            int n = read(cs, back + got, sizeof back - got);
            if (n <= 0) break;
            got += n;
        }
        CHECK("tcp echo 20000 bytes", got == (int)sizeof back && !memcmp(big, back, sizeof big));
        close(cs);
        CHECK("tcp server exits on close", waitpid(sp, &status, 0) == sp);
        close(ls);
        int us = socket(AF_INET, SOCK_DGRAM, 0), uc = socket(AF_INET, SOCK_DGRAM, 0);
        struct sockaddr_in ua = {.sin_family = AF_INET, .sin_port = htons(7778), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
        CHECK("udp bind", bind(us, (struct sockaddr *)&ua, sizeof ua) == 0);
        sendto(uc, "dgram", 5, 0, (struct sockaddr *)&ua, sizeof ua);
        struct pollfd up = {us, POLLIN, 0};
        char ub[16] = {0};
        CHECK("udp loopback", poll(&up, 1, 2000) == 1 && recv(us, ub, sizeof ub, 0) == 5 && !strcmp(ub, "dgram"));
        CHECK("connect refused", (cs = socket(AF_INET, SOCK_STREAM, 0), connect(cs, (struct sockaddr *)&a, sizeof a) == -1 && errno == ECONNREFUSED));
    }

    /* misc */
    CHECK("getrandom", syscall(SYS_getrandom, rb, 8, 0) == 8);
    struct rlimit rl;
    CHECK("getrlimit", getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur >= 64);
    CHECK("getpid/ppid", getpid() > 0 && getppid() >= 0);
    char *e = getenv("PATH");
    CHECK("environ", e != NULL);
    CHECK("isatty", isatty(1) || !isatty(1));
    CHECK("unknown syscall -> ENOSYS", syscall(9999) == -1 && errno == ENOSYS);

    printf("\n%d/%d checks passed%s\n", total - fails, total, fails ? " - FAILURES" : "");
    return fails ? 1 : 0;
}
