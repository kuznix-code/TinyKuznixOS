# Status and roadmap

Working (amd64, tested in QEMU + OVMF): UEFI boot from ISO, kernel, ring-3 ELF programs via Linux syscalls,
framebuffer desktop with draggable terminal + mouse (PS/2), tar initrd, tksh shell, framebuffer blit syscall.

Known gaps (honest list):
- Only amd64. arm64, riscv64, i686, armv7 are stubs (docs/PORTING.md).
- Single process, single address space: no fork/clone/pipe/wait, no signals, no threads. Therefore Alpine's busybox
  `sh` cannot spawn children yet; `execve` replaces the running program and the kernel restarts the init shell on exit.
- Alpine rootfs is fetched by script (`scripts/fetch-rootfs.sh`); the default ISO ships only the tiny built-in rootfs.
  Dynamic musl binaries are supported in the loader (PT_INTERP) but untested.
- Read-only rootfs (tar initrd in RAM). No disk, network, USB or sound drivers. PS/2 input only
  (QEMU/VMs and PS/2-emulating firmware; USB keyboards on real hardware need an xHCI driver).
- Minimum RAM about 80 MB (a 32 MiB window of physical memory is reserved for the user address space).
- No SMP, no interrupts (polled), user code runs with interrupts disabled (no preemption).
Next: per-process address spaces -> fork/vfork/wait/pipe -> busybox sh; xHCI+HID; virtio-gpu/net; arm64 port.
