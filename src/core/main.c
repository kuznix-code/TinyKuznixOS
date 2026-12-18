/* TinyKuznixOS - kernel main */
#include "../tk.h"

extern int g_respawn_init, g_strace;
static char conf_mode[16] = "server";
static char conf_init[96] = "/sbin/init";
static u64 cfg_num(const char *v) { u64 r = 0; int h = 0; if (v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) { h = 1; v += 2; }
    for (; *v; v++) { int d = *v >= '0' && *v <= '9' ? *v - '0' : (h && (*v | 32) >= 'a' && (*v | 32) <= 'f') ? (*v | 32) - 'a' + 10 : -1; if (d < 0) break; r = r * (h ? 16 : 10) + d; } return r; }
int g_i2c_hid_off;
int g_i2c_hid_addr;
u64 g_i2c_hid_base;
int g_tz_min; /* tz=+60 in /etc/tk.conf: minutes added to the CMOS clock for the desktop clock (the RTC is shown as is by default) */

static u64 dec(const char *s) { u64 v = 0; while (*s == ' ') s++; while (*s >= '0' && *s <= '9') v = v * 10 + (u64)(*s++ - '0'); return v; }

static void conf_load(void) {
    struct inode *i;
    /* /etc/tk.rootsize: MiB of the partition this system was installed on (written by tkinstall) */
    if (!vfs_lookup(vfs_root(), "/etc/tk.rootsize", 1, &i)) {
        char b[24]; int n = ino_read(i, 0, b, sizeof b - 1); iput(i);
        if (n > 0) { b[n] = 0; ramdisk_set_mib(dec(b)); }
    }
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
            else if (!strcmp(p, "i2c_hid")) g_i2c_hid_off = v[0] == '0';
            else if (!strcmp(p, "i2c_hid_addr")) g_i2c_hid_addr = (int)cfg_num(v);
            else if (!strcmp(p, "i2c_hid_base")) g_i2c_hid_base = cfg_num(v);
            else if (!strcmp(p, "tz")) { int sg = v[0] == '-' ? -1 : 1; const char *d = (v[0] == '-' || v[0] == '+') ? v + 1 : v; g_tz_min = sg * (int)dec(d); }
            else if (!strcmp(p, "rootsize")) ramdisk_set_mib(dec(v));
        }
        if (!e) break;
        p = e + 1;
    }
}

__attribute__((noreturn)) void kmain(struct bootinfo *bi) {
    serial_init();
    kprintf("\n" TK_NAME " " TK_VERSION " booting\n");
    mm_init(bi->pool_base, bi->pool_pages);
    for (u32 i = 0; i < bi->nreg; i++) mm_add_region(bi->reg[i].base, bi->reg[i].pages);
    vm_init(bi);
    cpu_init();
    vfs_init(bi->initrd, bi->initrd_size);
    conf_load();
    /* BIOS/GRUB kernel command line: mode=desktop|server, strace=1 (overrides /etc/tk.conf) */
    {
        const char *c = bi->cmdline;
        for (; *c; c++) {
            if ((c == bi->cmdline || c[-1] == ' ') && !strncmp(c, "mode=", 5)) {
                int n = 0;
                while (c[5 + n] && c[5 + n] != ' ' && n < (int)sizeof conf_mode - 1) { conf_mode[n] = c[5 + n]; n++; }
                conf_mode[n] = 0;
            }
            if ((c == bi->cmdline || c[-1] == ' ') && !strncmp(c, "strace=1", 8)) g_strace = 1;
        }
    }
#if TK_DESKTOP
    int gui = !strcmp(conf_mode, "desktop");
#else
    int gui = 0; /* server kernel: no desktop code is built in, whatever the config or command line says */
    strncpy0(conf_mode, "server", sizeof conf_mode);
#endif
    gui_init(bi, gui);
    sys_init(bi);
    sched_init();
    tty_init();

    klog("\x1b[96m" TK_NAME " " TK_VERSION "\x1b[0m - tiny kernel, Linux-ABI compatible\n");
    boot_ok("Memory: %d MB total, %d MB used, %d MB free, kernel heap %d KB, ramdisk %d MB", (int)(mem_total_bytes() >> 20),
            (int)(mem_used_bytes() >> 20), (int)(mem_free_bytes() >> 20), (int)(kheap_total() >> 10),
            (int)(ramdisk_pages >> 8));
    boot_ok("Display: %dx%d framebuffer, mode=%s", bi->fb_w, bi->fb_h, conf_mode);
    boot_ok("Root filesystem: initrd mounted (%d KB)", (int)(bi->initrd_size >> 10));
    if (!bi->initrd_size) boot_warn("no initrd.tar found on the boot volume");

    input_init();
    if (input_has_ps2()) boot_ok("Input: PS/2 keyboard and pointer"); else boot_warn("Input: no PS/2 controller (USB only)");
    pci_init();
#if CONFIG_DRV_USB
    usb_init();
#endif
    i2c_hid_init(bi->tsc_per_ms);
    net_init();
    hda_init();
#if CONFIG_DRV_BLK
    blk_init();
#endif
    if (timer_init(bi->tsc_per_ms)) boot_ok("Timer: LAPIC periodic tick at %d Hz, preemptive scheduling", HZ);
    else boot_warn("no LAPIC timer: cooperative scheduling only");

    spawn_init(conf_init);
    boot_ok("Starting %s", conf_init);
    /* tkinit starts the desktop itself when it reaches its final target; any other init gets it right away */
    if (gui && strcmp(conf_init, "/sbin/tkinit")) gui_start();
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
