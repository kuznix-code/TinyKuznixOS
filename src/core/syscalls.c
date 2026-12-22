/* TinyKuznixOS - Linux x86_64 syscall dispatcher.
 *
 * Every number of the x86_64 table (0-334 and 424-462) has an explicit disposition, documented in docs/SYSCALLS.md:
 * implemented, accepted as a harmless no-op, or rejected with the errno Linux itself uses when a feature is absent
 * (ENOSYS, EPERM, EAFNOSUPPORT, ...). Numbers beyond the table return ENOSYS and are logged once. */
#include "sys.h"
#include "../net/net.h"
#include "abi.h"

int tty_getc_nb(void);
static u8 warned[1024 / 8];

s64 tk_syscall_dispatch(struct regs *r) {
    int nr = (int)r->rax;
    int ok = 0;
    s64 rc = fs_syscall(nr, r, &ok);
    if (ok) return rc;
    rc = proc_syscall(nr, r, &ok);
    if (ok) return rc;
    switch (nr) {
    /* ---- BSD sockets (AF_INET) ---- */
    case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49: case 50: case 51: case 52: case 54: case 55:
    case 288: case 299: case 307: return sock_syscall(nr, r);
    /* ---- SysV IPC / POSIX shm: not available ---- */
    case 29: case 30: case 31: case 64: case 65: case 66: case 67: case 68: case 69: case 70: case 71: case 220:
        return -ENOSYS;
    /* ---- TinyKuznixOS extensions ---- */
    case 1000: { /* fb_info(u32[2]) */
        u32 wh[2];
        gfx_info(&wh[0], &wh[1]);
        return copy_to_user(r->rdi, wh, 8);
    }
    case 1001: /* fb_blit(x, y, w, h, pixels) - desktop builds only */
#if TK_DESKTOP
        if (!uaccess_ok(r->r8, r->rdx * r->r10 * 4, 0)) return -EFAULT;
        gfx_blit((int)r->rdi, (int)r->rsi, (int)r->rdx, (int)r->r10, (const u32 *)r->r8);
        return 0;
#else
        return -ENOSYS;
#endif
    case 1009: /* set_wallpaper(w, h, pixels): w=0 clears; desktop builds only */
#if TK_DESKTOP
        if (r->rdi && !uaccess_ok(r->rdx, r->rdi * r->rsi * 4, 0)) return -EFAULT;
        { int e = gfx_set_wallpaper((int)r->rdi, (int)r->rsi, (const u32 *)r->rdx); if (!e) gui_refresh(); return e; }
#else
        return -ENOSYS;
#endif
    case 1010: /* set_theme(0 default | 1 bfdi) */
#if TK_DESKTOP
        gfx_set_theme((int)r->rdi); gui_refresh(); return 0;
#else
        return -ENOSYS;
#endif
    case 1012: { /* gui_menu_set(buf, len): start-menu entries, NUL separated names; desktop builds only */
#if TK_DESKTOP
        char kb[4096];
        if (A1 > sizeof kb) return -EINVAL;
        if (copy_from_user(kb, A0, A1)) return -EFAULT;
        return gui_menu_set(kb, (int)A1);
#else
        return -ENOSYS;
#endif
    }
    case 1013: /* gui_menu_poll: index picked in the start menu (>= 1000: 1000 shut down, 1001 restart), -1 = none */
#if TK_DESKTOP
        return gui_menu_poll();
#else
        return -ENOSYS;
#endif
#if TK_DESKTOP
    case 1030: { /* win_create(w, h, title): app window with a w*h 0x00RRGGBB surface; returns its id */
        char tt[32]; int n = 0;
        while (n < 31) { char ch; if (copy_from_user(&ch, A2 + n, 1)) return -EFAULT; if (!ch) break; tt[n++] = ch; }
        tt[n] = 0;
        return gui_win_create((int)A0, (int)A1, tt, current->tgid, (int)A3);
    }
    case 1031: return gui_win_present((int)A0, A1, (int)A2, (int)A3, current->tgid); /* win_present(id, pixels, y0, y1) */
    case 1032: return gui_win_event((int)A0, A1, current->tgid);                      /* win_event(id, struct {s32 type,a,b,c} *) -> 1/0 */
    case 1034: return gui_win_size((int)A0, current->tgid);                           /* win_size(id) -> (w << 16) | h of the (possibly clamped) surface */
    case 1033: if ((int)A0 >= 0) { gui_win_close((int)A0); } return 0;                  /* win_close(id) */
#endif
    case 1014: gui_hold_set((int)A0); return 0; /* a Linux GUI program owns the screen (1) / hands it back (0) */
    case 1015: { /* sound_play(pcm, bytes, rate, channels): 16-bit PCM, asynchronous */
        if (A1 < 128 || A1 > (1u << 20)) return -EINVAL;
        u8 *kb = kmalloc(A1);
        if (!kb) return -ENOMEM;
        s64 e = copy_from_user(kb, A0, A1) ? -EFAULT : hda_play(kb, A1, (u32)A2, (u32)A3);
        kfree(kb);
        return e;
    }
    case 1016: { /* sound_wait: until the current sound has finished (at most 10 s) */
        static char snd_chan;
        for (int i = 0; i < 500 && hda_busy(); i++) sleep_timeout(&snd_chan, 20);
        return 0;
    }
    case 1040: { /* abi_hint(abi): the next execve of an image with no ABI marker runs under ABI_* (0 = clear); returns -ENOSYS if not compiled in */
        if (r->rdi >= ABI_COUNT) return -EINVAL;
        if (r->rdi && !abi_compiled((int)r->rdi)) return -ENOSYS;
        current->abi_hint = (u8)r->rdi;
        return 0;
    }
    case 1041: return current->abi; /* abi_get(): ABI_* of the calling process */
    case 1017: return hda_present();
    case 1002: return tty_getc_nb(); /* non-blocking key read, -1 if none */
    case 1006: return net_info_syscall(r->rdi);
    case 1050: { /* wifi_status(char[160]): returns the driver state */
        char b[160] = {0};
        int st = wifi_status(b, sizeof b);
        return copy_to_user(r->rdi, b, sizeof b) ? -EFAULT : st;
    }
    case 1011: return net_renew_syscall();
    case 1003: gui_idle(); return 0;
    case 1004: /* gui_refresh: repaint the desktop after drawing over it */
        gui_refresh();
        return 0;
    case 1005: return gui_enabled();
    case 1008: return gui_pending(); /* 1 while the desktop is requested but not started yet */
    case 1007: gui_start(); return 0; /* gui_start: init reached its target, bring up the desktop (mode=desktop) */
    }
    if (nr >= 0 && nr < 1024 && !(warned[nr >> 3] & (1 << (nr & 7)))) {
        warned[nr >> 3] |= (u8)(1 << (nr & 7));
        kprintf("[syscall] unknown number %d from %s\n", nr, current->comm);
    }
    return -ENOSYS;
}
