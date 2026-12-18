/* TinyKuznixOS - console tty: line discipline (canonical/raw, echo, signals), job control hooks, termios ioctls */
#include "../tk.h"

#define ISIG 1
#define ICANON 2
#define ECHO 8
#define ECHOE 0x10
#define ECHOK 0x20
#define ECHOCTL 0x200
#define ICRNL 0400
#define INLCR 0100
#define IGNCR 0200
#define OPOST 1
#define ONLCR 4
#define VINTR 0
#define VQUIT 1
#define VERASE 2
#define VKILL 3
#define VEOF 4
#define VTIME 5
#define VMIN 6
#define VSUSP 10
#define VWERASE 14

static struct ktermios {
    u32 iflag, oflag, cflag, lflag;
    u8 line, cc[19];
} tio = {0x500, 5, 0xBF, 0x8A3B, 0, {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22}};

#define RING 4096
static u8 ring[RING];
static unsigned rh, rt;
static u8 cur[256];
static int curlen;
static int eof_pending;
static int fg_pgrp, tty_sid;
static struct { u16 row, col, xp, yp; } winsz = {30, 80, 0, 0};

void tty_init(void) {
    int c, r;
    term_size(&c, &r);
    if (c && r) { winsz.col = (u16)c; winsz.row = (u16)r; }
}
void tty_set_fg(int pgrp) { fg_pgrp = pgrp; }
/* window closed: hang up the foreground job and the session leader so the console shell exits */
void tty_hangup(void) { if (fg_pgrp > 1) kill_pgrp(fg_pgrp, 1); if (tty_sid > 1) kill_pgrp(tty_sid, 1); }
int tty_fg(void) { return fg_pgrp; }
void tty_set_sid(int sid) { tty_sid = sid; }

static void out(const char *s, int n) {
    for (int i = 0; i < n; i++) {
        if (s[i] == '\n' && (tio.oflag & OPOST) && (tio.oflag & ONLCR)) serial_putc('\r');
        serial_putc(s[i]);
    }
    if ((tio.oflag & OPOST) && (tio.oflag & ONLCR)) term_write_nl(s, n);
    else term_write(s, n);
}
static void echo_ch(u8 c) {
    if (!(tio.lflag & ECHO)) return;
    if (c < 32 && c != '\n' && c != '\t' && (tio.lflag & ECHOCTL)) {
        char b[2] = {'^', (char)(c + 64)};
        out(b, 2);
        return;
    }
    out((const char *)&c, 1);
}
static void ring_put(u8 c) {
    if (rt - rh < RING) ring[rt++ % RING] = c;
}
static void flush_line(void) {
    for (int i = 0; i < curlen; i++) ring_put(cur[i]);
    curlen = 0;
}

static void tty_input_raw(int c);
void tty_input(int c) {
    if (gui_key_hook(c)) return; /* a focused app window (desktop) takes the key */
    tty_input_raw(c);
}
static void tty_input_raw(int c) {
    u8 ch = (u8)c;
    if (tio.iflag & ICRNL) { if (ch == '\r') ch = '\n'; }
    else if ((tio.iflag & IGNCR) && ch == '\r') return;
    else if ((tio.iflag & INLCR) && ch == '\n') ch = '\r';
    if (tio.lflag & ISIG) {
        int sig = 0;
        if (ch == tio.cc[VINTR]) sig = SIGINT;
        else if (ch == tio.cc[VQUIT]) sig = SIGQUIT;
        else if (ch == tio.cc[VSUSP]) sig = SIGTSTP;
        if (sig) {
            echo_ch(ch);
            if (tio.lflag & ECHO) out("\n", 1);
            curlen = 0;
            if (fg_pgrp) kill_pgrp(fg_pgrp, sig);
            wake_chan(&io_event);
            return;
        }
    }
    if (tio.lflag & ICANON) {
        if (ch == tio.cc[VERASE] || ch == 8) {
            if (curlen > 0) {
                u8 d = cur[--curlen];
                if ((tio.lflag & ECHO) && (tio.lflag & ECHOE)) {
                    out("\b \b", 3);
                    if (d < 32 && (tio.lflag & ECHOCTL)) out("\b \b", 3);
                }
            }
            return;
        }
        if (ch == tio.cc[VKILL]) {
            while (curlen > 0) {
                curlen--;
                if ((tio.lflag & ECHO) && (tio.lflag & ECHOE)) out("\b \b", 3);
            }
            return;
        }
        if (ch == tio.cc[VWERASE]) {
            while (curlen > 0 && cur[curlen - 1] == ' ') { curlen--; if (tio.lflag & ECHO) out("\b \b", 3); }
            while (curlen > 0 && cur[curlen - 1] != ' ') { curlen--; if (tio.lflag & ECHO) out("\b \b", 3); }
            return;
        }
        if (ch == tio.cc[VEOF]) {
            flush_line();
            eof_pending = 1;
            wake_chan(&io_event);
            return;
        }
        if (curlen < (int)sizeof cur - 1) {
            cur[curlen++] = ch;
            echo_ch(ch);
        }
        if (ch == '\n') {
            flush_line();
            wake_chan(&io_event);
        }
        return;
    }
    ring_put(ch);
    echo_ch(ch);
    wake_chan(&io_event);
}

void kbd_push_key(int c) { tty_input(c); }

static int bg_check(void) {
    if (tty_sid && current->sid == tty_sid && fg_pgrp && current->pgid != fg_pgrp) {
        struct ksigaction *a = &current->sh->act[SIGTTIN];
        if (a->handler == SIG_IGN || (current->sigblocked & (1ULL << (SIGTTIN - 1)))) return -EIO;
        kill_pgrp(current->pgid, SIGTTIN);
        return -ERESTARTSYS;
    }
    return 0;
}

s64 tty_read(struct file *f, char *kbuf, u64 n) {
    int br = bg_check();
    if (br) return br;
    for (;;) {
        unsigned av = rt - rh;
        if (av) {
            if (n > av) n = av;
            if (tio.lflag & ICANON) { /* a read returns at most one line */
                u64 k = 0;
                while (k < n && rh != rt) {
                    u8 c = ring[rh++ % RING];
                    kbuf[k++] = (char)c;
                    if (c == '\n') break;
                }
                return (s64)k;
            }
            for (u64 k = 0; k < n; k++) kbuf[k] = (char)ring[rh++ % RING];
            return (s64)n;
        }
        if (eof_pending) { eof_pending = 0; return 0; }
        if (f && (f->flags & O_NONBLOCK)) return -EAGAIN;
        if (signal_pending(current)) return -ERESTARTSYS;
        if (!(tio.lflag & ICANON) && tio.cc[VMIN] == 0) {
            if (tio.cc[VTIME] == 0) return 0;
            if (sleep_timeout(&io_event, tio.cc[VTIME] * 100ULL)) return 0;
            continue;
        }
        sleep_on(&io_event);
    }
}

s64 tty_write(const char *kbuf, u64 n) {
    char tmp[256];
    u64 done = 0;
    while (done < n) {
        u64 c = n - done > sizeof tmp ? sizeof tmp : n - done;
        memcpy(tmp, kbuf + done, c);
        out(tmp, (int)c);
        done += c;
    }
    return (s64)n;
}

int tty_poll(int ev) {
    int r = 0;
    if (rt != rh || eof_pending) r |= 1;
    r |= 4;
    return r & ev;
}

s64 tty_ioctl(u64 req, u64 arg) {
    switch (req) {
    case 0x5401: case 0x5402: case 0x5403: case 0x5404: /* TCGETS TCSETS TCSETSW TCSETSF */
        if (req == 0x5401) return copy_to_user(arg, &tio, 36);
        if (copy_from_user(&tio, arg, 36)) return -EFAULT;
        if (req == 0x5404) rh = rt = 0;
        if (!(tio.lflag & ICANON) && curlen) flush_line();
        return 0;
    case 0x5413: { /* TIOCGWINSZ */
        int c, r;
        term_size(&c, &r);
        if (c && r) { winsz.col = (u16)c; winsz.row = (u16)r; }
        return copy_to_user(arg, &winsz, 8);
    }
    case 0x5414: return copy_from_user(&winsz, arg, 8);
    case 0x540F: { u32 v = (u32)fg_pgrp; return copy_to_user(arg, &v, 4); }
    case 0x5410: { u32 v; if (copy_from_user(&v, arg, 4)) return -EFAULT; fg_pgrp = (int)v; return 0; }
    case 0x5429: { u32 v = (u32)tty_sid; return copy_to_user(arg, &v, 4); }
    case 0x540E: /* TIOCSCTTY */
        if (current->sid == current->tgid) { tty_sid = current->sid; fg_pgrp = current->pgid; }
        return 0;
    case 0x5422: return 0; /* TIOCNOTTY */
    case 0x541B: { u32 v = rt - rh; return copy_to_user(arg, &v, 4); } /* FIONREAD */
    case 0x540B: if (arg == 0 || arg == 2) rh = rt = 0; return 0; /* TCFLSH */
    case 0x540A: case 0x5409: return 0; /* TCXONC, TCSBRK */
    case 0x5424: { u32 v = 0; return copy_to_user(arg, &v, 4); } /* TIOCGETD */
    case 0x4B3B: { u32 v = 0; return copy_to_user(arg, &v, 4); } /* KDGETMODE: KD_TEXT */
    case 0x4B3A: gui_hold_set(arg == 1); return 0;  /* KDSETMODE: KD_GRAPHICS (an X server) takes the screen away from the desktop, KD_TEXT gives it back */
    case 0x4B44: case 0x4B45: return 0;            /* KDSKBMODE */
    case 0x4B46: { u32 v = 3; return copy_to_user(arg, &v, 4); } /* KDGKBMODE: unicode */
    case 0x5412: { u8 c; if (copy_from_user(&c, arg, 1)) return -EFAULT; tty_input_raw(c); return 0; } /* TIOCSTI: tkapps types commands into the terminal */
    case 0x5600: { u32 v = 1; return copy_to_user(arg, &v, 4); }          /* VT_OPENQRY: vt1 */
    case 0x5601: { u8 m[8] = {0}; return copy_to_user(arg, m, 8); }        /* VT_GETMODE: VT_AUTO */
    case 0x5602: case 0x5605: case 0x5606: case 0x5607: return 0;       /* VT_SETMODE / RELDISP / ACTIVATE / WAITACTIVE */
    case 0x5603: { u16 m[3] = {1, 0, 2}; return copy_to_user(arg, m, 6); } /* VT_GETSTATE: vt1 active */
    }
    return -ENOTTY;
}

int tty_getc_nb(void) {
    if (rt == rh) return -1;
    return ring[rh++ % RING];
}
