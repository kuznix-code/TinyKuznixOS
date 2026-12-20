# Linux syscall coverage (x86_64 numbers)

Dispatch order: filesystem (`sys_fs.c`) -> process/memory/time (`sys_proc.c`) -> sockets/IPC fallback (`syscalls.c`).
Each syscall is either **implemented**, **a harmless stub** (success with a neutral result), or answered with the errno Linux gives
when the feature is unavailable (`ENOSYS`, `EPERM`, `ENOTSUP`...). Anything not listed returns `ENOSYS` and is logged once on the
serial console, which is what musl/busybox expect (they fall back). The table is a summary; `src/core/sys_*.c` is authoritative. Set `strace=1` in `/etc/tk.conf` to trace calls.

| Area | Syscalls |
|---|---|
| Files | read write open openat openat2 close creat lseek pread64 pwrite64 readv writev preadv pwritev preadv2 pwritev2 stat fstat lstat newfstatat statx statfs fstatfs access faccessat faccessat2 truncate ftruncate fallocate fsync fdatasync sync syncfs sendfile copy_file_range splice(basic) |
| Directories | getdents getdents64 mkdir mkdirat rmdir rename renameat renameat2 link linkat unlink unlinkat symlink symlinkat readlink readlinkat getcwd chdir fchdir chroot(stub) |
| Metadata | chmod fchmod fchmodat chown fchown lchown fchownat utime utimes futimesat utimensat umask mknod mknodat getxattr/setxattr family (ENODATA/ENOTSUP) |
| FDs | dup dup2 dup3 fcntl ioctl (tty/termios/winsize/FIONREAD/FIONBIO) pipe pipe2 socketpair eventfd eventfd2 memfd_create close_range flock |
| Multiplexing | poll ppoll select pselect6 epoll_create(1) epoll_ctl epoll_wait epoll_pwait(2) inotify_* (stub) |
| Memory | mmap munmap mprotect mremap brk madvise msync mlock family mincore membarrier(stub) |
| Processes | fork vfork clone clone3 execve execveat exit exit_group wait4 waitid getpid getppid gettid getpgid setpgid getsid setsid set_tid_address set_robust_list get_robust_list prctl arch_prctl unshare(EPERM) |
| Credentials | getuid geteuid getgid getegid setuid setgid setreuid setresuid getresuid getgroups setgroups capget capset |
| Signals | rt_sigaction rt_sigprocmask rt_sigreturn rt_sigpending rt_sigsuspend rt_sigtimedwait rt_sigqueueinfo sigaltstack kill tkill tgkill pause signalfd(stub) |
| Time | gettimeofday time clock_gettime clock_getres clock_nanosleep nanosleep getitimer setitimer alarm timer_* (stub) timerfd_* (stub) times |
| Sync | futex (WAIT WAKE BITSET REQUEUE CMP_REQUEUE WAKE_OP PI as plain locks) |
| System | uname sysinfo getrlimit setrlimit prlimit64 getrusage getrandom reboot sethostname gethostname syslog sched_* (affinity/yield/getparam) getcpu mount/umount2 (pseudo filesystems) |
| Sockets | socket(AF_INET: TCP, UDP, ICMP ping) socketpair(AF_UNIX) bind listen accept accept4 connect send sendto sendmsg recv recvfrom recvmsg shutdown getsockname getpeername setsockopt (accepted, ignored) getsockopt; AF_INET6: EAFNOSUPPORT; sendmmsg/recvmmsg; AF_UNIX named stream sockets (path and abstract names, SO_PEERCRED; no SCM_RIGHTS) |
| IPC | SysV shm/sem/msg: ENOSYS (musl does not need them) |
| Not supported | ptrace, bpf, perf_event_open, io_uring, keyctl, namespaces, seccomp (errno returned) |

TinyKuznixOS extensions: 1000 fb_info, 1001 fb_blit, 1002 non-blocking key read, 1003 gui_idle, 1004 gui_refresh, 1005 gui_enabled, 1006 net_info (interface/address/counters), 1007 gui_start (switch the boot console to the desktop), 1008 gui_pending (1 = desktop mode wants to start).

## TinyKuznixOS extensions added in beta4
- 1040 `abi_hint(abi)`: run the next exec of an unmarked image under ABI_* (0 clears). 1041 `abi_get()`: the caller's ABI. See ABI.md.
