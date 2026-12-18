/* tksh - small POSIX-ish shell: quotes, $VAR/$?, pipelines, < > >> 2>, && || ; &, cd/export/exit/..., history-less line editing via the tty */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAXW 128
static int last;

struct cmd { char *argv[MAXW]; int argc; char *in, *out, *err; int app, bg; };

static void expand(const char *s, char *o, size_t max) {
    size_t n = 0;
    for (; *s && n + 1 < max; s++) {
        if (*s == '$' && (isalpha((unsigned char)s[1]) || s[1] == '_' || s[1] == '?' || s[1] == '{')) {
            char name[64]; int k = 0, br = s[1] == '{';
            s += 1 + br;
            if (*s == '?') name[k++] = *s++;
            else while ((isalnum((unsigned char)*s) || *s == '_') && k < 63) name[k++] = *s++;
            name[k] = 0;
            if (br && *s == '}') s++;
            s--;
            char tmp[16];
            const char *v;
            if (!strcmp(name, "?")) { snprintf(tmp, sizeof tmp, "%d", last); v = tmp; } else v = getenv(name);
            while (v && *v && n + 1 < max) o[n++] = *v++;
        } else o[n++] = *s;
    }
    o[n] = 0;
}

/* tokenizer: returns next token in tok (words keep quotes resolved); ops are returned as their own tokens with *isop=1 */
static const char *lex(const char *p, char *tok, int *isop, int *quoted) {
    while (*p == ' ' || *p == '\t') p++;
    *isop = 0; *quoted = 0;
    if (!*p) return NULL;
    if (*p == '#') return NULL;
    if (strchr("|&;<>", *p)) {
        int i = 0; tok[i++] = *p;
        if ((*p == '|' || *p == '&' || *p == '>') && p[1] == *p) tok[i++] = *++p;
        tok[i] = 0; *isop = 1; return p + 1;
    }
    char raw[512]; int n = 0;
    while (*p && !strchr(" \t|&;<>", *p) && n < 500) {
        if (*p == '\'') { *quoted = 1; p++; while (*p && *p != '\'') raw[n++] = *p++, raw[n - 1] = raw[n - 1] == '$' ? 1 : raw[n - 1]; if (*p) p++; }
        else if (*p == '"') { *quoted = 1; p++; while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; raw[n++] = *p++; } if (*p) p++; }
        else if (*p == '\\' && p[1]) { p++; raw[n++] = *p++; }
        else raw[n++] = *p++;
    }
    raw[n] = 0;
    char ex[512]; expand(raw, ex, sizeof ex);
    for (char *q = ex; *q; q++) if (*q == 1) *q = '$';
    strcpy(tok, ex);
    return p;
}

static int builtin(struct cmd *c) {
    char **a = c->argv;
    if (!c->argc) return 1;
    if (!strcmp(a[0], "cd")) { const char *d = a[1] ? a[1] : getenv("HOME"); if (!d) d = "/"; if (chdir(d)) { fprintf(stderr, "cd: %s: %s\n", d, strerror(errno)); last = 1; } else last = 0; return 1; }
    if (!strcmp(a[0], "exit")) exit(a[1] ? atoi(a[1]) : last);
    if (!strcmp(a[0], "export")) { for (int i = 1; i < c->argc; i++) { char *e = strchr(a[i], '='); if (e) { *e = 0; setenv(a[i], e + 1, 1); } } last = 0; return 1; }
    if (!strcmp(a[0], "unset")) { for (int i = 1; i < c->argc; i++) unsetenv(a[i]); last = 0; return 1; }
    if (!strcmp(a[0], "pwd")) { char b[512]; if (getcwd(b, sizeof b)) puts(b); last = 0; return 1; }
    if (!strcmp(a[0], "exec") && c->argc > 1) { execvp(a[1], a + 1); perror(a[1]); last = 127; return 1; }
    if (!strcmp(a[0], ":") || !strcmp(a[0], "true")) { last = 0; return 1; }
    if (!strcmp(a[0], "false")) { last = 1; return 1; }
    if (!strcmp(a[0], "help")) { puts("tksh builtins: cd exit export unset pwd exec true false help. Programs are searched in $PATH. Supports | < > >> 2> && || ; &, quotes, $VAR, $?"); last = 0; return 1; }
    return 0;
}

static void redir(const char *path, int fd, int flags) {
    int f = open(path, flags, 0644);
    if (f < 0) { fprintf(stderr, "tksh: %s: %s\n", path, strerror(errno)); _exit(1); }
    dup2(f, fd); close(f);
}

/* run a pipeline of n commands; returns exit status of the last (or 0 if backgrounded) */
static int run_pipe(struct cmd *cs, int n) {
    if (n == 1 && !cs[0].in && !cs[0].out && !cs[0].err && builtin(&cs[0])) return last;
    pid_t pids[16]; int prev = -1;
    for (int i = 0; i < n; i++) {
        int fd[2] = {-1, -1};
        if (i < n - 1 && pipe(fd)) { perror("pipe"); return 1; }
        pid_t p = fork();
        if (p < 0) { perror("fork"); return 1; }
        if (!p) {
            signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL); signal(SIGTSTP, SIG_DFL);
            if (prev >= 0) { dup2(prev, 0); close(prev); }
            if (fd[1] >= 0) { dup2(fd[1], 1); close(fd[0]); close(fd[1]); }
            if (cs[i].in) redir(cs[i].in, 0, O_RDONLY);
            if (cs[i].out) redir(cs[i].out, 1, O_WRONLY | O_CREAT | (cs[i].app ? O_APPEND : O_TRUNC));
            if (cs[i].err) redir(cs[i].err, 2, O_WRONLY | O_CREAT | O_TRUNC);
            if (builtin(&cs[i])) _exit(last);
            execvp(cs[i].argv[0], cs[i].argv);
            fprintf(stderr, "tksh: %s: %s\n", cs[i].argv[0], errno == ENOENT ? "command not found" : strerror(errno));
            _exit(errno == ENOENT ? 127 : 126);
        }
        pids[i] = p;
        if (prev >= 0) close(prev);
        if (fd[1] >= 0) close(fd[1]);
        prev = fd[0];
    }
    if (cs[n - 1].bg) { printf("[bg] %d\n", pids[n - 1]); return 0; }
    int st = 0;
    for (int i = 0; i < n; i++) {
        int s; while (waitpid(pids[i], &s, 0) < 0 && errno == EINTR);
        if (i == n - 1) st = s;
    }
    if (WIFSIGNALED(st)) { if (WTERMSIG(st) != SIGINT) fprintf(stderr, "%s\n", strsignal(WTERMSIG(st))); return 128 + WTERMSIG(st); }
    return WEXITSTATUS(st);
}

static void run_line(const char *line) {
    char tok[512]; int isop, q;
    struct cmd cs[16]; int n = 0; memset(cs, 0, sizeof cs);
    char store[MAXW * 16][1]; (void)store;
    const char *p = line;
    int cond = 0; /* 0 always run, 1 run if last==0 (&&), 2 run if last!=0 (||) */
    int skipping = 0;
    int pending_redir = 0; /* 1 '<', 2 '>', 3 '>>', 4 '2>' (via "2" word before '>') */
    for (;;) {
        const char *np = lex(p, tok, &isop, &q);
        int end = !np;
        int sep = 0;
        if (!end && isop) {
            if (!strcmp(tok, "<")) { pending_redir = 1; p = np; continue; }
            if (!strcmp(tok, ">")) { pending_redir = 2; p = np; continue; }
            if (!strcmp(tok, ">>")) { pending_redir = 3; p = np; continue; }
            if (!strcmp(tok, "|")) { if (n < 15) n++; p = np; continue; }
            sep = 1;
        }
        if (!end && !isop) {
            struct cmd *c = &cs[n];
            if (pending_redir) {
                char *d = strdup(tok);
                if (pending_redir == 1) c->in = d; else if (pending_redir == 2 || pending_redir == 3) { if (c->argc && !strcmp(c->argv[c->argc - 1], "2") && pending_redir == 2) { c->argc--; free(c->argv[c->argc]); c->err = d; } else { c->out = d; c->app = pending_redir == 3; } }
                pending_redir = 0;
            } else if (c->argc < MAXW - 1) c->argv[c->argc++] = strdup(tok);
            p = np; continue;
        }
        /* end of a pipeline: ; && || & or end of line */
        int bg = sep && !strcmp(tok, "&");
        int ncmd = n + (cs[n].argc ? 1 : 0);
        if (ncmd > 0 && !skipping) { cs[ncmd - 1].bg = bg; last = run_pipe(cs, ncmd); }
        for (int i = 0; i < 16; i++) { for (int j = 0; j < cs[i].argc; j++) free(cs[i].argv[j]); free(cs[i].in); free(cs[i].out); free(cs[i].err); }
        memset(cs, 0, sizeof cs); n = 0;
        if (end) break;
        if (sep && !strcmp(tok, "&&")) skipping = last != 0;
        else if (sep && !strcmp(tok, "||")) skipping = last == 0;
        else skipping = 0;
        (void)cond;
        p = np;
    }
}

static int read_line(char *buf, int max, const char *prompt) {
    if (isatty(0)) { fputs(prompt, stdout); fflush(stdout); }
    int n = 0, c;
    while (n < max - 1) {
        char ch; int r = read(0, &ch, 1);
        if (r < 0 && errno == EINTR) { n = 0; fputs("\n", stdout); if (isatty(0)) { fputs(prompt, stdout); fflush(stdout); } continue; }
        if (r <= 0) return n ? (buf[n] = 0, 1) : -1;
        c = ch;
        if (c == '\n') break;
        buf[n++] = (char)c;
    }
    buf[n] = 0;
    return n;
}

/* tksh is the interactive shell (and /bin/sh).  It only understands simple command lines, so everything that is not an interactive
 * session - `sh script`, `sh -c ...`, scripts piped into it, `#!/bin/sh` scripts such as apk's package triggers - is handed to busybox
 * ash when the image has busybox.  TKSH_NATIVE=1 forces tksh itself. */
static void delegate_to_ash(int argc, char **argv) {
    if (getenv("TKSH_NATIVE") || access("/bin/busybox", X_OK)) return;
    char **na = malloc(sizeof(char *) * ((size_t)argc + 2));
    if (!na) return;
    na[0] = "ash";
    for (int i = 1; i < argc; i++) na[i] = argv[i];
    na[argc] = NULL;
    execv("/bin/busybox", na);
}

int main(int argc, char **argv) {
    if (argc > 1 || !isatty(0)) delegate_to_ash(argc, argv);
    signal(SIGINT, SIG_IGN); signal(SIGQUIT, SIG_IGN); signal(SIGTSTP, SIG_IGN); signal(SIGTTOU, SIG_IGN);
    if (!getenv("PATH")) setenv("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin", 1);
    if (!getenv("HOME")) setenv("HOME", "/", 1);
    setenv("SHELL", "tksh", 1);
    if (argc > 2 && !strcmp(argv[1], "-c")) { run_line(argv[2]); return last; }
    if (argc > 1) {
        int f = open(argv[1], O_RDONLY);
        if (f < 0) { perror(argv[1]); return 127; }
        dup2(f, 0); close(f);
    }
    char line[1024], prompt[600], cwd[400];
    if (isatty(0)) puts("TinyKuznixOS tksh - type 'help' for builtins, 'tkfetch' for system info");
    for (;;) {
        if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "?");
        snprintf(prompt, sizeof prompt, "\033[1;32m%s@tinykuznix\033[0m:\033[1;34m%s\033[0m%s ", getuid() ? "user" : "root", cwd, getuid() ? "$" : "#");
        int n = read_line(line, sizeof line, prompt);
        if (n < 0) { if (isatty(0)) { puts("exit"); } break; }
        if (n) run_line(line);
    }
    return last;
}
