# Foreign syscall ABIs (0.2.0.beta4)

Every process has an *ABI personality* (`task->abi`). It is chosen at `execve` from the image and decides how its `syscall` instruction is read:

| ABI | Detected from | Convention |
|---|---|---|
| Linux | default | rax = number, args rdi rsi rdx r10 r8 r9 |
| FreeBSD / OpenBSD / NetBSD | ELF `EI_OSABI` 9 / 12 / 2, or a `PT_NOTE` vendor name | BSD: error = carry flag + positive errno |
| Darwin | Mach-O magic | rax = class<<24 \| nr (BSD class 2, Mach traps 1, machdep 3) |
| Windows | `MZ` PE32+ x86-64 | NT service numbers (Windows 10/11 x64) + a Win32 shim |
| Zircon | `PT_NOTE` "Fuchsia"/"Zircon" | TinyKuznixOS-private numbers (`userland`'s `TKZX_*` in `src/core/abi.h`), result `zx_status_t` |

A binary without a marker can be forced with `tkabi ABI PROGRAM` (syscall 1040; syscall 1041 returns the current ABI). `tkabi --list` shows which ABIs are built in. Each ABI is a menuconfig switch (Foreign syscall ABIs).

The BSD/Darwin tables (`src/core/abi_tables.h`) are **generated from the upstream sources** (`syscalls.master`, headers, XNU `syscall_sw.c`, the j00ru NT table) by `tools/genabi.py`; numbers are not typed from memory. Calls are translated to the Linux implementation (flags, errno, signals, clock ids, rlimits, `struct stat` layouts).

## Limits (read this)
- **Static binaries only.** No rtld/dyld, no ntdll/kernel32 DLLs. A PE's imports are bound to kernel-side thunks (a kernel32/msvcrt subset: console I/O, heap, VirtualAlloc, files, time, a mini `printf`); unresolved imports log and return 0. No TEB/GS, SEH, CRT start-up or TLS: freestanding / minimal-import console programs.
- Mach-O: freestanding x86-64 with `LC_UNIXTHREAD`; no `LC_MAIN`, no dylibs, no `%gs` TLS, no Mach IPC (`mach_msg` fails).
- BSD/Darwin: signal handlers are accepted but never delivered; no sockets, directory reads, threads or `sysctl` (ENOENT).
- Zircon: no handle table; VMOs are just sizes, `vmar_map` returns fresh zeroed memory.
- **Not run-tested.** The sandbox this was written in has no QEMU: the kernel code compiles warning-free, but has not been booted. `tools/mkabitests.py` builds six hand-assembled `hello` programs (installed in `/usr/share/abitests`, run with `run.sh`) so you can check each ABI on a real boot.
