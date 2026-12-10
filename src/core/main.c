/* TinyKuznixOS - kernel main */
#include "../tk.h"

extern int g_respawn_init, g_strace;
static char conf_mode[16] = "server";
static char conf_init[96] = "/sbin/init";

static void conf_load(void) {
    struct inode *i;
    if (vfs_lookup(vfs_root(), "/etc/tk.conf", 1, &i)) return;
    static char buf[1024];
    int n = ino_read(i, 0, buf, sizeof buf - 1);
    iput(i);
    if (n <= 0) return;
    buf[n] = 0;
    for (char *p = buf; *p;) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        char *eq = strchr(p, '=');
        if (eq && p[0] != '#') {
            *eq = 0;
            char *v = eq + 1;
            u64 l = strlen(v);
            while (l && (v[l - 1] == '\r' || v[l - 1] == ' ')) v[--l] = 0;
            if (!strcmp(p, "mode")) strncpy0(conf_mode, v, sizeof conf_mode);
            else if (!strcmp(p, "gui")) strncpy0(conf_mode, v[0] == '1' ? "desktop" : "server", sizeof conf_mode);
            else if (!strcmp(p, "strace")) g_strace = v[0] == '1';
            else if (!strcmp(p, "init")) strncpy0(conf_init, v, sizeof conf_init);
        }
        if (!e) break;
        p = e + 1;
    }
}

__attribute__((noreturn)) void kmain(struct bootinfo *bi) {
    serial_init();
    kprintf("\n" TK_NAME " " TK_VERSION " booting\n");
    mm_init(bi->pool_base, bi->pool_pages);
    vm_init(bi);
    cpu_init();
    vfs_init(bi->initrd, bi->initrd_size);
    conf_load();
    int gui = !strcmp(conf_mode, "desktop");
    gui_init(bi, gui);
    sys_init(bi);
    sched_init();
    tty_init();

    klog("\x1b[96m" TK_NAME " " TK_VERSION "\x1b[0m - tiny kernel, Linux-ABI compatible\n");
    boot_ok("Memory: %d MB usable, %d MB free, kernel heap %d KB", (int)(bi->ram_bytes >> 20),
            (int)((mm_free_pages() * 4096 + kheap_free()) >> 20), (int)(kheap_total() >> 10));
    boot_ok("Display: %dx%d framebuffer, mode=%s", bi->fb_w, bi->fb_h, conf_mode);
    boot_ok("Root filesystem: initrd mounted (%d KB)", (int)(bi->initrd_size >> 10));
    if (!bi->initrd_size) boot_warn("no initrd.tar found on the boot volume");

    input_init();
    if (input_has_ps2()) boot_ok("Input: PS/2 keyboard and pointer"); else boot_warn("Input: no PS/2 controller (USB only)");
    pci_init();
    usb_init();
    net_init();
    if (timer_init(bi->tsc_per_ms)) boot_ok("Timer: LAPIC periodic tick at %d Hz, preemptive scheduling", HZ);
    else boot_warn("no LAPIC timer: cooperative scheduling only");

    spawn_init(conf_init);
    boot_ok("Starting %s", conf_init);
    for (;;) {
        if (g_respawn_init) {
            g_respawn_init = 0;
            struct task *z = task_by_tid(1);
            if (z && z->state == TS_ZOMBIE) {
                klog("\n\x1b[31m[init exited with status %d - restarting]\x1b[0m\n", z->exit_status);
                for (int i = 1; i < NTASK; i++) /* tear down everything that is left */
                    if (tasks[i].state != TS_FREE && tasks[i].state != TS_ZOMBIE && &tasks[i] != z) {
                        tasks[i].sigpending |= 1ULL << (SIGKILL - 1);
                        wake_task(&tasks[i]);
                    }
                for (int spin = 0; spin < 1000 && task_count() > 1; spin++) schedule();
                reap_task(z);
                spawn_init(conf_init);
            }
        }
        schedule();
        poll_devices();
        if (tk_have_ticks) {
            irq_on();
            __asm__ volatile("hlt");
            irq_off();
        } else {
            cpu_relax();
        }
    }
}
