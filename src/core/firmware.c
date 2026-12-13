/* TinyKuznixOS - firmware loader (optional).  Drivers that need a binary blob (Wi-Fi, some NICs/GPUs) call
 *     const u8 *data; u64 len;
 *     if (fw_request("rtlwifi/rtl8821cufw.bin", &data, &len) == 0) { ... use ...; fw_release(data); }
 * The file is looked up in the root filesystem like the Linux firmware loader does: /lib/firmware, /usr/lib/firmware
 * and /lib/firmware/updates.  Blobs come from the linux-firmware package (Alpine: apk add linux-firmware-rtlwifi, or
 * copy files in at build time with `make FW="rtlwifi/rtl8821cufw.bin"`, see docs/FIRMWARE.md).  Compressed blobs
 * (.zst / .xz) are not decompressed: decompress them on the host first.  Disabled with CONFIG_FIRMWARE=n. */
#include "../tk.h"

#define FW_MAX (16ULL << 20)

#if CONFIG_FIRMWARE
static const char *const dirs[] = {"/lib/firmware/updates/", "/lib/firmware/", "/usr/lib/firmware/"};

static int name_ok(const char *n) {
    u64 l = strlen(n);
    if (!l || l > 120 || n[0] == '/') return 0;
    for (u64 i = 0; i + 1 < l; i++) if (n[i] == '.' && n[i + 1] == '.') return 0; /* no ".." escapes */
    return 1;
}

/* returns 0 and a kmalloc'd copy, or -ENOENT / -ENOSYS (only a compressed copy exists) / -EFBIG / -ENOMEM / -EINVAL */
int fw_request(const char *name, const u8 **data, u64 *len) {
    if (!name || !data || !len || !name_ok(name)) return -EINVAL;
    int compressed = 0;
    for (unsigned d = 0; d < sizeof dirs / sizeof *dirs; d++) {
        char path[256];
        ksnprintf(path, sizeof path, "%s%s", dirs[d], name);
        struct inode *ino = NULL;
        if (vfs_lookup(vfs_root(), path, 1, &ino) == 0 && ino) {
            if ((ino->mode & 0170000) != S_IFREG) { iput(ino); continue; }
            u64 sz = ino->size;
            if (!sz || sz > FW_MAX) { iput(ino); return sz ? -EFBIG : -EINVAL; }
            u8 *buf = kmalloc(sz);
            if (!buf) { iput(ino); return -ENOMEM; }
            int r = ino_read(ino, 0, buf, sz);
            iput(ino);
            if (r < 0 || (u64)r != sz) { kfree(buf); return -EIO; }
            *data = buf; *len = sz;
            kprintf("firmware: loaded %s (%llu bytes)\n", path, (unsigned long long)sz);
            return 0;
        }
        static const char *const ext[] = {".zst", ".xz"};
        for (int e = 0; e < 2; e++) {
            ksnprintf(path, sizeof path, "%s%s%s", dirs[d], name, ext[e]);
            if (vfs_lookup(vfs_root(), path, 1, &ino) == 0 && ino) { iput(ino); compressed = 1; }
        }
    }
    kprintf(compressed ? "firmware: %s exists only compressed (.zst/.xz); decompress it first\n" : "firmware: %s not found\n", name);
    return compressed ? -ENOSYS : -ENOENT;
}
void fw_release(const u8 *data) { if (data) kfree((void *)data); }
#else
int fw_request(const char *name, const u8 **data, u64 *len) { (void)name; (void)data; (void)len; return -ENOENT; }
void fw_release(const u8 *data) { (void)data; }
#endif
