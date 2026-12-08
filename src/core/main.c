/* TinyKuznixOS - kernel main */
#include "../tk.h"

static const u8 *conf_data;
static u64 conf_len;

static int conf_get(const char *key, char *out, int max) {
    u64 kl = strlen(key);
    for (u64 i = 0; i < conf_len;) {
        u64 j = i;
        while (j < conf_len && conf_data[j] != '\n') j++;
        if (j - i > kl && !memcmp(conf_data + i, key, kl) && conf_data[i + kl] == '=') {
            int n = 0;
            for (u64 k = i + kl + 1; k < j && n < max - 1; k++) if (conf_data[k] != '\r') out[n++] = (char)conf_data[k];
            out[n] = 0;
            return 1;
        }
        i = j + 1;
    }
    return 0;
}

__attribute__((noreturn)) void kmain(struct bootinfo *bi) {
    serial_init();
    kprintf("\n" TK_NAME " " TK_VERSION " booting\n");
    mm_init(bi->pool_base, bi->pool_pages);
    vm_init(bi);
    cpu_init();
    tar_init(bi->initrd, bi->initrd_size);

    int isdir;
    char val[96];
    if (tar_lookup("/etc/tk.conf", &conf_data, &conf_len, &isdir)) conf_data = NULL, conf_len = 0;
    int gui = 1;
    if (conf_get("gui", val, sizeof val)) gui = val[0] == '1';
    gui_init(bi, gui);
    input_init();
    sys_init(bi);

    klog("\x1b[96m" TK_NAME " " TK_VERSION "\x1b[0m - tiny non-Linux kernel with a Linux syscall shim\n");
    klog("RAM %d MB usable, %d MB free after boot, fb %dx%d, initrd %d KB\n", (int)(bi->ram_bytes >> 20),
         (int)(mm_free_pages() >> 8), bi->fb_w, bi->fb_h, (int)(bi->initrd_size >> 10));
    if (!bi->initrd_size) klog("\x1b[31mno initrd.tar found on the boot volume\x1b[0m\n");

    char init[96] = "/bin/tksh";
    conf_get("init", init, sizeof init);
    for (;;) {
        const char *av[2] = {init, NULL};
        u64 entry, sp;
        int r = elf_exec(init, 1, av, NULL, &entry, &sp);
        if (r) {
            klog("\x1b[31mcannot start %s (error %d); halting\x1b[0m\n", init, r);
            for (;;) { gui_idle(); cpu_relax(); }
        }
        u64 code = tk_run_user(entry, sp);
        { extern volatile int tk_in_syscall; tk_in_syscall = 0; }
        gui_refresh();
        klog("\n[%s exited with status %d - restarting]\n", init, (int)code);
    }
}
