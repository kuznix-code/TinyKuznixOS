#!/usr/bin/env python3
"""genabi.py - generate src/core/abi_tables.h (syscall numbers, errno/signal/flag translation) for the foreign ABIs.

Nothing in the generated header is typed from memory: the numbers come from the upstream tables

    FreeBSD  sys/kern/syscalls.master        https://github.com/freebsd/freebsd-src
    OpenBSD  sys/kern/syscalls.master        https://github.com/openbsd/src
    NetBSD   sys/kern/syscalls.master        https://github.com/NetBSD/src
    Darwin   bsd/kern/syscalls.master        https://github.com/apple-oss-distributions/xnu  (+ osfmk/kern/syscall_sw.c: Mach traps)
    Windows  x64 NT service numbers          https://github.com/j00ru/windows-syscalls (Windows 10 1507..22H2 must agree)

and the flag / errno / signal values from each system's <sys/{fcntl,mman,errno,signal,time,resource}.h>.

    tools/genabi.py --fetch [DIR]      download the upstream files into DIR (default build/abiref)
    tools/genabi.py [DIR] [OUT]        write OUT (default src/core/abi_tables.h) from DIR

The result is committed; re-run it only to refresh against newer upstream sources.  Zircon (Fuchsia) has no stable public
syscall numbering (the vDSO owns it), so its table is TinyKuznixOS's own, see src/core/abi.h.
"""
import json, os, re, sys, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')
GH = 'https://raw.githubusercontent.com'
SRC = {
    'fb': GH + '/freebsd/freebsd-src/main/sys', 'ob': GH + '/openbsd/src/master/sys',
    'nb': GH + '/NetBSD/src/trunk/sys', 'xn': GH + '/apple-oss-distributions/xnu/main/bsd'}
HDRS = ['fcntl', 'mman', 'errno', 'signal', 'time', 'resource']
FILES = {
    'freebsd.master': SRC['fb'] + '/kern/syscalls.master', 'openbsd.master': SRC['ob'] + '/kern/syscalls.master',
    'netbsd.master': SRC['nb'] + '/kern/syscalls.master', 'xnu.master': SRC['xn'] + '/kern/syscalls.master',
    'mach_traps.c': GH + '/apple-oss-distributions/xnu/main/osfmk/kern/syscall_sw.c',
    'nt.json': GH + '/j00ru/windows-syscalls/master/x64/json/nt-per-system.json'}
# the BSD trees keep their headers under sys/sys/, xnu under bsd/sys/
for a in SRC:
    for h in HDRS: FILES['%s_%s.h' % (a, h)] = '%s/sys/%s.h' % (SRC[a], h)

ABIS = ['fb', 'ob', 'nb', 'xn']
ABINAME = {'fb': 'FreeBSD', 'ob': 'OpenBSD', 'nb': 'NetBSD', 'xn': 'Darwin'}

# canonical operations; the C side (src/core/abi.c) implements each one once for every BSD-style ABI.
OPS = ['exit', 'fork', 'read', 'write', 'open', 'close', 'wait4', 'link', 'unlink', 'chdir', 'fchdir', 'chmod', 'fchmod', 'chown', 'lchown',
       'getpid', 'getppid', 'getuid', 'geteuid', 'getgid', 'getegid', 'access', 'sync', 'kill', 'dup', 'dup2', 'pipe', 'pipe2',
       'umask', 'mkdir', 'rmdir', 'rename', 'symlink', 'readlink', 'fsync', 'readv', 'writev', 'munmap', 'mprotect', 'madvise',
       'mmap', 'lseek', 'pread', 'pwrite', 'truncate', 'ftruncate', 'ioctl', 'fcntl', 'gettimeofday', 'nanosleep',
       'clock_gettime', 'clock_getres', 'getrlimit', 'getcwd', 'getrandom', 'getentropy', 'issetugid', 'sysctl', 'sigprocmask',
       'sigaction', 'sched_yield', 'stat', 'lstat', 'fstat', 'fstatat', 'openat', 'unlinkat', 'readlinkat', 'faccessat', 'mkdirat',
       'execve', 'setsid', 'poll', 'thread_selfid']
NAMES = {   # (abi, op) -> upstream names to look for (default: [op])
    ('xn', 'stat'): ['stat64'], ('xn', 'fstat'): ['fstat64'], ('xn', 'lstat'): ['lstat64'], ('xn', 'fstatat'): ['fstatat64'],
    ('fb', 'getcwd'): ['__getcwd'], ('ob', 'getcwd'): ['__getcwd'], ('nb', 'getcwd'): ['__getcwd'],
    ('fb', 'sysctl'): ['__sysctl'], ('nb', 'sysctl'): ['__sysctl'], ('xn', 'sysctl'): ['sysctl'],
    ('nb', 'sigaction'): ['__sigaction_sigtramp'], ('ob', 'sysctl'): ['sysctl'],
    ('fb', 'exit'): ['exit', '_exit'], ('ob', 'exit'): ['exit', '_exit'], ('nb', 'exit'): ['exit', '_exit'], ('xn', 'exit'): ['exit', '_exit'],
    ('fb', 'getentropy'): [], ('ob', 'getrandom'): [], ('xn', 'getrandom'): [], ('nb', 'getentropy'): [],
    ('fb', 'pipe'): [], ('xn', 'pipe2'): [], ('xn', 'nanosleep'): [], ('xn', 'clock_gettime'): [], ('xn', 'clock_getres'): [],
    ('fb', 'thread_selfid'): [], ('ob', 'thread_selfid'): [], ('nb', 'thread_selfid'): [],
}
CONSTS = {  # name -> (header, symbols to try in order)
    'o_nonblock': ('fcntl', ['O_NONBLOCK']), 'o_append': ('fcntl', ['O_APPEND']), 'o_creat': ('fcntl', ['O_CREAT']),
    'o_trunc': ('fcntl', ['O_TRUNC']), 'o_excl': ('fcntl', ['O_EXCL']), 'o_nofollow': ('fcntl', ['O_NOFOLLOW']),
    'o_directory': ('fcntl', ['O_DIRECTORY']), 'o_cloexec': ('fcntl', ['O_CLOEXEC']), 'o_noctty': ('fcntl', ['O_NOCTTY']),
    'f_dupfd_cloexec': ('fcntl', ['F_DUPFD_CLOEXEC']), 'at_fdcwd': ('fcntl', ['AT_FDCWD']),
    'at_symlink_nofollow': ('fcntl', ['AT_SYMLINK_NOFOLLOW']), 'at_removedir': ('fcntl', ['AT_REMOVEDIR']),
    'at_eaccess': ('fcntl', ['AT_EACCESS']),
    'map_anon': ('mman', ['MAP_ANON', 'MAP_ANONYMOUS']), 'map_shared': ('mman', ['MAP_SHARED']),
    'map_private': ('mman', ['MAP_PRIVATE']), 'map_fixed': ('mman', ['MAP_FIXED']),
    'clk_realtime': ('time', ['CLOCK_REALTIME']), 'clk_monotonic': ('time', ['CLOCK_MONOTONIC']),
    'clk_process': ('time', ['CLOCK_PROCESS_CPUTIME_ID']), 'clk_thread': ('time', ['CLOCK_THREAD_CPUTIME_ID']),
    'rlim_inf': ('resource', ['RLIM_INFINITY']),
}
RLIM = {'CPU': 0, 'FSIZE': 1, 'DATA': 2, 'STACK': 3, 'CORE': 4, 'RSS': 5, 'NPROC': 6, 'NOFILE': 7, 'MEMLOCK': 8, 'AS': 9}
LSIG = dict(HUP=1, INT=2, QUIT=3, ILL=4, TRAP=5, ABRT=6, BUS=7, FPE=8, KILL=9, USR1=10, SEGV=11, USR2=12, PIPE=13, ALRM=14,
            TERM=15, CHLD=17, CONT=18, STOP=19, TSTP=20, TTIN=21, TTOU=22, URG=23, XCPU=24, XFSZ=25, VTALRM=26, PROF=27,
            WINCH=28, IO=29, SYS=31)
# NT services implemented by src/core/abi_win.c (Windows 10 / 11 x64 numbering)
NT_OPS = ['NtClose', 'NtReadFile', 'NtWriteFile', 'NtAllocateVirtualMemory', 'NtFreeVirtualMemory', 'NtProtectVirtualMemory',
          'NtTerminateProcess', 'NtTerminateThread', 'NtDelayExecution', 'NtYieldExecution', 'NtQueryPerformanceCounter',
          'NtQuerySystemTime', 'NtCreateFile', 'NtOpenFile', 'NtQueryInformationFile', 'NtSetInformationFile',
          'NtFlushBuffersFile', 'NtQueryInformationProcess']
MACH_TRAPS = ['_kernelrpc_mach_vm_allocate_trap', '_kernelrpc_mach_vm_deallocate_trap', '_kernelrpc_mach_vm_protect_trap',
              'mach_reply_port', 'thread_self_trap', 'task_self_trap', 'host_self_trap', 'mach_msg_trap', 'swtch_pri', 'swtch',
              'thread_switch', 'mach_timebase_info_trap', 'mach_wait_until_trap']


def fetch(d):
    os.makedirs(d, exist_ok=True)
    for name, url in FILES.items():
        print('fetch', url)
        with urllib.request.urlopen(url, timeout=60) as r, open(os.path.join(d, name), 'wb') as f: f.write(r.read())


def records(path):
    cur, out = None, []
    for ln in open(path, errors='replace'):
        if re.match(r'^\d+\s', ln):
            if cur: out.append(cur)
            cur = ln.rstrip('\n')
        elif cur is not None and ln[:1] in ' \t' and ln.strip():
            cur += ' ' + ln.strip()
        else:
            if cur: out.append(cur)
            cur = None
    if cur: out.append(cur)
    return out


def master(path, abi):
    """-> {name: number} of the implemented (non-compat, non-obsolete) syscalls"""
    res = {}
    for r in records(path):
        m = re.match(r'^(\d+)\s+(.*)$', r)
        nr, rest = int(m[1]), m[2]
        toks = rest.split()
        if abi == 'fb': ty = toks[1] if len(toks) > 1 else ''
        elif abi == 'xn': ty = toks[1] if len(toks) > 1 else ''
        else: ty = toks[0]
        if abi == 'fb' and not re.match(r'(STD|NOPROTO)\b', ty): continue
        if abi == 'ob' and not ty.startswith('STD'): continue
        if abi == 'nb' and not re.match(r'(STD|NOERR)\b', ty): continue
        if abi == 'xn' and ty != 'ALL': continue
        b = rest.find('{')
        if b < 0: continue
        if abi == 'nb':
            m2 = re.search(r'\{\s*[^|]*\|\w*\|\w*\|(\w+)\(', rest)
            end = rest.rfind('}')
            alias = rest[end + 1:].split()
            name = alias[0] if alias else (m2[1] if m2 else None)
        else:
            m2 = re.search(r'\{\s*[^(]*?\b(\w+)\s*\(', rest[b:])
            name = m2[1] if m2 else None
        if not name: continue
        if name.startswith('sys_'): name = name[4:]
        if name in ('nosys', 'enosys'): continue
        res.setdefault(name, nr)
    return res


def defines(path):
    d = {}
    for ln in open(path, errors='replace'):
        m = re.match(r'\s*#\s*define\s+([A-Za-z_]\w*)\s+(.*)', ln)
        if m: d[m[1]] = m[2]
    return d


def ev(expr, defs, depth=0):
    if depth > 6: return None
    e = re.sub(r'/\*.*?\*/', '', expr)
    e = re.sub(r'/\*.*$', '', e).split('//')[0].strip()
    e = re.sub(r'\b(0x[0-9a-fA-F]+|\d+)[uUlL]+\b', r'\1', e)
    e = re.sub(r'\((?:int|long|unsigned|u_int|uint32_t|u_long|__uint32_t)\)', '', e)
    def sub(m):
        s = m[0]
        if s in defs:
            v = ev(defs[s], defs, depth + 1)
            return '(%d)' % v if v is not None else 'None'
        return s
    e = re.sub(r'\b[A-Za-z_]\w*\b', lambda m: sub(m) if not re.match(r'0[xX]', m[0]) else m[0], e)
    e = re.sub(r'\b0([0-7]+)\b', r'0o\1', e)
    if not re.fullmatch(r'[\s0-9a-fxXo()|&<>~+\-*^]+', e.replace('None', '')): return None
    try: return int(eval(e, {'__builtins__': {}}, {}))
    except Exception: return None


def linux_errnos():
    d = {}
    for f in ('/usr/include/asm-generic/errno-base.h', '/usr/include/asm-generic/errno.h'):
        for ln in open(f):
            m = re.match(r'#define\s+(E\w+)\s+(\d+)', ln)
            if m: d.setdefault(int(m[2]), []).append(m[1])
    return d


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    d = a[0] if a else os.path.join(ROOT, 'build', 'abiref')
    if '--fetch' in sys.argv:
        fetch(d); return
    out = a[1] if len(a) > 1 else os.path.join(ROOT, 'src', 'core', 'abi_tables.h')
    L = []
    w = L.append
    w('/* GENERATED by tools/genabi.py from the upstream FreeBSD / OpenBSD / NetBSD / XNU / NT tables - do not edit.')
    w(' * Regenerate: tools/genabi.py --fetch && tools/genabi.py */')
    w('#pragma once')
    w('')
    w('enum bsd_op {')
    w('    BOP_NONE = 0,')
    for o in OPS: w('    BOP_%s,' % o.upper())
    w('    BOP_COUNT')
    w('};')
    w('enum { ABI_FB = 0, ABI_OB = 1, ABI_NB = 2, ABI_XN = 3 }; /* index into abi_consts[] / abi_errno[] / abi_sig[] */')
    w('struct abi_consts {')
    for c in CONSTS: w('    u64 %s;' % c)
    w('    u8 rlim[16]; /* ABI RLIMIT_* -> Linux RLIMIT_*, 0xff = unknown */')
    w('};')
    w('')
    errs = linux_errnos()
    mx = 0
    for abi in ABIS:
        m = master(os.path.join(d, {'fb': 'freebsd', 'ob': 'openbsd', 'nb': 'netbsd', 'xn': 'xnu'}[abi] + '.master'), abi)
        tab = {}
        missing = []
        for o in OPS:
            names = NAMES.get((abi, o), [o])
            nr = None
            for n in names:
                if n in m: nr = m[n]; break
            if nr is None:
                if names: missing.append(o)
                continue
            tab[nr] = o
            if abi == 'xn' and (names[0] + '_nocancel') in m: tab[m[names[0] + '_nocancel']] = o
        if abi == 'xn' and 'getentropy' in m: tab[m['getentropy']] = 'getentropy'
        if abi == 'xn' and 'thread_selfid' in m: tab[m['thread_selfid']] = 'thread_selfid'
        size = max(tab) + 1
        mx = max(mx, size)
        w('/* %s: %d syscalls mapped; not found upstream: %s */' % (ABINAME[abi], len(tab), ' '.join(missing) or '-'))
        w('static const u8 abi_%s_op[%d] = {' % (abi, size))
        for nr in sorted(tab): w('    [%d] = BOP_%s,' % (nr, tab[nr].upper()))
        w('};')
        w('#define ABI_%s_NOPS %d' % (abi.upper(), size))
        w('')
    # consts, errno, signals
    cs, ers, sgs = {}, {}, {}
    w('static const struct abi_consts abi_consts[4] = {')
    for abi in ABIS:
        defs = {h: defines(os.path.join(d, '%s_%s.h' % (abi, h))) for h in HDRS}
        w('    { /* %s */' % ABINAME[abi])
        for c, (h, syms) in CONSTS.items():
            v = None
            for s in syms:
                if s in defs[h]: v = ev(defs[h][s], defs[h]);
                if v is not None: break
            if v is None and c == 'rlim_inf': v = 0x7fffffffffffffff
            if v is None and c == 'f_dupfd_cloexec': v = 0xffffffff
            if v is None and c in ('at_eaccess',): v = 0
            if v is None and c.startswith('clk_'): v = 0xffffffff
            if v is None and c in ('o_cloexec', 'o_directory', 'o_nofollow', 'o_noctty', 'at_symlink_nofollow', 'at_removedir', 'at_fdcwd') : v = 0
            if v is None: sys.exit('genabi: %s %s not found in %s_%s.h' % (ABINAME[abi], c, abi, h))
            w('        %s,' % ('0x%xULL' % (v & 0xffffffffffffffff)))
        rl = [0xff] * 16
        for k, lv in RLIM.items():
            sym = 'RLIMIT_' + k
            if sym in defs['resource']:
                n = ev(defs['resource'][sym], defs['resource'])
                if n is not None and 0 <= n < 16: rl[n] = lv
        w('        {%s},' % ', '.join(str(x) for x in rl))
        w('    },')
        # errno: Linux -> ABI
        ed = {k: ev(v, defs['errno']) for k, v in defs['errno'].items() if re.match(r'E[A-Z0-9]+$', k)}
        tab = [0] * 134
        for n, names in errs.items():
            if n >= 134: continue
            val = None
            order = list(names)
            for nm in order:
                if ed.get(nm) is not None: val = ed[nm]; break
            if val is None or val < 0 or val > 255: val = ed.get('EINVAL', 22)
            tab[n] = val
        ers[abi] = tab
        # signals: ABI -> Linux
        sg = [0] * 34
        for nm, ln in LSIG.items():
            sym = 'SIG' + nm
            if sym in defs['signal']:
                n = ev(defs['signal'][sym], defs['signal'])
                if n is not None and 0 < n < 34: sg[n] = ln
        sgs[abi] = sg
    w('};')
    w('')
    for abi in ABIS:
        w('static const u8 abi_errno_%s[134] = { /* Linux errno -> %s errno */' % (abi, ABINAME[abi]))
        for i in range(0, 134, 16): w('    ' + ', '.join(str(x) for x in ers[abi][i:i + 16]) + ',')
        w('};')
    w('static const u8 *const abi_errno[4] = { abi_errno_fb, abi_errno_ob, abi_errno_nb, abi_errno_xn };')
    for abi in ABIS:
        w('static const u8 abi_sig_%s[34] = { /* %s signal -> Linux signal */' % (abi, ABINAME[abi]))
        w('    ' + ', '.join(str(x) for x in sgs[abi]) + ',')
        w('};')
    w('static const u8 *const abi_sig[4] = { abi_sig_fb, abi_sig_ob, abi_sig_nb, abi_sig_xn };')
    w('')
    # Mach traps
    mt = {}
    for ln in open(os.path.join(d, 'mach_traps.c'), errors='replace'):
        m = re.match(r'/\*\s*(\d+)\s*\*/\s*MACH_TRAP\((\w+),', ln)
        if m and m[2] in MACH_TRAPS: mt[m[2]] = int(m[1])
    w('/* Mach traps (class 1) from osfmk/kern/syscall_sw.c */')
    w('enum {')
    for n in MACH_TRAPS:
        if n not in mt: sys.exit('genabi: Mach trap %s not found' % n)
        w('    MT_%s = %d,' % (n.strip('_').upper(), mt[n]))
    w('};')
    w('')
    # NT services
    nt = json.load(open(os.path.join(d, 'nt.json')))
    win10 = [nt['Windows 10'][v] for v in nt['Windows 10']]
    win11 = [nt['Windows 11 and Server'][v] for v in nt['Windows 11 and Server']]
    w('/* NT service numbers (x64). Identical in every Windows 10 (1507..22H2) build; the Windows 11 / Server 2022+ builds below')
    w(' * agree except where listed. Windows 7/8 use different numbers and are not supported. */')
    w('enum nt_op {')
    w('    NTOP_NONE = 0,')
    for n in NT_OPS: w('    NTOP_%s,' % n[2:].upper())
    w('    NTOP_COUNT')
    w('};')
    w('static const struct { u16 nr; u8 op; const char *name; } nt_services[] = {')
    for n in NT_OPS:
        vals = {t[n] for t in win10}
        if len(vals) != 1: sys.exit('genabi: %s differs across Windows 10 builds: %s' % (n, vals))
        v = vals.pop()
        v11 = {t.get(n) for t in win11}
        note = '' if v11 == {v} else ' /* Windows 11 builds differ: %s */' % sorted(x for x in v11 if x is not None)
        w('    { %d, NTOP_%s, "%s" },%s' % (v, n[2:].upper(), n, note))
    w('};')
    w('')
    # Darwin/BSD x86_64 syscall convention note
    open(out, 'w').write('\n'.join(L) + '\n')
    print('wrote', out, '(%d lines)' % len(L))


if __name__ == '__main__':
    main()
