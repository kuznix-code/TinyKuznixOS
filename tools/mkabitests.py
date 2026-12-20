#!/usr/bin/env python3
"""mkabitests.py OUTDIR - hand-assemble tiny static test programs for every foreign ABI the kernel understands.
Each one prints a line ("hello from <abi>") and exits with status 0, using only that ABI's own system-call convention:
  hello.freebsd hello.openbsd hello.netbsd hello.darwin (Mach-O) hello.zircon hello.windows.exe (PE, NT services only)
Run them inside TinyKuznixOS:  /usr/share/abitests/run.sh   (prints PASS/FAIL per ABI).  No assembler or cross compiler needed."""
import os, struct, sys

def elf(code, msg, osabi=0, note=None):
    """static ELF64 x86-64: one RWX PT_LOAD at 0x400000 holding headers, code and message; optional PT_NOTE vendor name"""
    base = 0x400000
    nph = 2 if note else 1
    hdr = 64 + 56 * nph
    notebytes = b''
    if note:
        nm = note.encode() + b'\0'
        notebytes = struct.pack('<III', len(nm), 0, 1) + nm.ljust((len(nm) + 3) & ~3, b'\0')
    off_note = hdr
    off_code = hdr + len(notebytes)
    off_code = (off_code + 15) & ~15
    msgva = base + off_code + len(code)  # code is position independent except for this address (patched in)
    body = code.replace(b'\x00\x00\x00\x00MSG!', struct.pack('<I', msgva), 1) if False else code
    return base, hdr, notebytes, off_code

def asm_write_exit(abi, msg, msgva):
    """machine code; msgva is the absolute address of msg"""
    n = len(msg)
    mov_edi_1 = b'\xbf\x01\x00\x00\x00'
    mov_esi = b'\xbe' + struct.pack('<I', msgva)
    mov_edx = b'\xba' + struct.pack('<I', n)
    sc = b'\x0f\x05'
    xor_edi = b'\x31\xff'
    if abi in ('freebsd', 'openbsd', 'netbsd'):
        return (b'\xb8\x04\x00\x00\x00' + mov_edi_1 + mov_esi + mov_edx + sc +        # write = 4 on all three
                b'\xb8\x01\x00\x00\x00' + xor_edi + sc)                               # exit = 1
    if abi == 'zircon':  # TKZX_debug_write = 3, TKZX_process_exit = 1: rdi = buf, rsi = len
        return (b'\xb8\x03\x00\x00\x00' + b'\xbf' + struct.pack('<I', msgva) + b'\xbe' + struct.pack('<I', n) + sc +
                b'\xb8\x01\x00\x00\x00' + xor_edi + sc)
    raise ValueError(abi)

def make_elf(abi, osabi, note=None):
    msg = ('hello from %s\n' % abi).encode()
    base = 0x400000
    nph = 2 if note else 1
    hdr = 64 + 56 * nph
    nb = b''
    if note:
        nm = note.encode() + b'\0'
        nb = struct.pack('<III', len(nm), 0, 1) + nm.ljust((len(nm) + 3) & ~3, b'\0')
    code_off = (hdr + len(nb) + 15) & ~15
    msgva = base + code_off + 64  # code is < 64 bytes; message follows at a fixed offset
    code = asm_write_exit(abi, msg, msgva)
    assert len(code) <= 64
    img = bytearray(code_off + 64 + len(msg))
    img[code_off:code_off + len(code)] = code
    img[code_off + 64:] = msg
    e_ident = b'\x7fELF' + bytes([2, 1, 1, osabi]) + b'\0' * 8
    ehdr = e_ident + struct.pack('<HHIQQQIHHHHHH', 2, 62, 1, base + code_off, 64, 0, 0, 64, 56, nph, 64, 0, 0)
    ph = struct.pack('<IIQQQQQQ', 1, 7, 0, base, base, len(img), len(img), 0x1000)
    if note:
        ph += struct.pack('<IIQQQQQQ', 4, 4, hdr, base + hdr, base + hdr, len(nb), len(nb), 4)
    img[:len(ehdr)] = ehdr
    img[64:64 + len(ph)] = ph
    img[hdr:hdr + len(nb)] = nb
    return bytes(img)

def make_macho():
    """freestanding x86_64 Mach-O (LC_UNIXTHREAD), non-PIE segment at 0x400000 (inside this kernel's low window)"""
    msg = b'hello from darwin\n'
    base = 0x400000
    # Darwin BSD syscalls: rax = 0x2000000 | nr ; write = 4, exit = 1
    ncmds, thread_sz = 2, 16 + 21 * 8
    seg_sz = 72 + 0
    hdr_sz = 32 + seg_sz + thread_sz
    code_off = (hdr_sz + 15) & ~15
    msgva = base + code_off + 64
    code = (b'\xb8\x04\x00\x00\x02' + b'\xbf\x01\x00\x00\x00' + b'\xbe' + struct.pack('<I', msgva) + b'\xba' + struct.pack('<I', len(msg)) + b'\x0f\x05' +
            b'\xb8\x01\x00\x00\x02' + b'\x31\xff' + b'\x0f\x05')
    assert len(code) <= 64
    total = code_off + 64 + len(msg)
    seg = struct.pack('<II16sQQQQIIII', 0x19, seg_sz, b'__TEXT', base, (total + 0xfff) & ~0xfff, 0, total, 7, 7, 0, 0)
    state = [0] * 21
    state[16] = base + code_off  # rip
    thr = struct.pack('<IIII', 5, thread_sz, 4, 42) + struct.pack('<21Q', *state)
    head = struct.pack('<IiiIIIII', 0xfeedfacf, 0x01000007, 3, 2, ncmds, seg_sz + thread_sz, 0, 0)
    img = bytearray(total)
    img[:len(head)] = head
    img[32:32 + len(seg)] = seg
    img[32 + len(seg):32 + len(seg) + len(thr)] = thr
    img[code_off:code_off + len(code)] = code
    img[code_off + 64:] = msg
    return bytes(img)

def make_pe():
    """minimal PE32+ at ImageBase 0x400000 (inside the low window, no relocations needed), no imports: NtWriteFile + NtTerminateProcess"""
    msg = b'hello from windows\n'
    base, align = 0x400000, 0x1000
    # layout: headers 0x200 raw bytes, one .text section at RVA 0x1000 / file offset 0x200
    text_rva = 0x1000
    msg_rva = text_rva + 0x80
    iosb_rva = text_rva + 0xc0
    # NtWriteFile(h=rcx->r10, event, apc, apcctx, iosb, buf, len, off, key): handle 8 = stdout; syscall number 8
    code = bytearray()
    code += b'\x48\x83\xec\x58'                                # sub rsp, 0x58
    code += b'\x45\x31\xc0\x45\x31\xc9\x31\xd2'                 # r8 = r9 = rdx = 0
    code += b'\x49\xc7\xc2\x08\x00\x00\x00'                    # mov r10, 8 (stdout handle)
    code += b'\x48\xb8' + struct.pack('<Q', base + iosb_rva)   # mov rax, iosb
    code += b'\x48\x89\x44\x24\x28'                            # [rsp+0x28] = iosb
    code += b'\x48\xb8' + struct.pack('<Q', base + msg_rva)    # mov rax, buf
    code += b'\x48\x89\x44\x24\x30'                            # [rsp+0x30] = buf
    code += b'\x48\xc7\x44\x24\x38' + struct.pack('<I', len(msg))  # [rsp+0x38] = len
    code += b'\x48\xc7\x44\x24\x40\x00\x00\x00\x00'            # [rsp+0x40] = 0 (offset)
    code += b'\x48\xc7\x44\x24\x48\x00\x00\x00\x00'            # [rsp+0x48] = 0 (key)
    code += b'\xb8\x08\x00\x00\x00\x0f\x05'                    # mov eax, 8 ; syscall
    code += b'\x49\xc7\xc2\xff\xff\xff\xff\x31\xd2'            # r10 = -1 (current process), rdx = 0 (status)
    code += b'\xb8\x2c\x00\x00\x00\x0f\x05'                    # NtTerminateProcess = 0x2c
    assert len(code) < 0x80
    text = bytearray(0x200)
    text[:len(code)] = code
    text[0x80:0x80 + len(msg)] = msg
    dos = bytearray(0x40); dos[:2] = b'MZ'; struct.pack_into('<I', dos, 0x3c, 0x40)
    coff = struct.pack('<4sHHIIIHH', b'PE\0\0', 0x8664, 1, 0, 0, 0, 240, 0x0022)
    opt = struct.pack('<HBBIIIIIQIIHHHHHHIIIIHHQQQQII', 0x20b, 14, 0, 0x200, 0, 0, text_rva, text_rva, base, align, 0x200,
                      6, 0, 0, 0, 6, 0, 0, 0x2000, 0x200, 0, 3, 0x8160, 0x100000, 0x1000, 0x100000, 0x1000, 0, 16)
    opt += b'\0' * (240 - len(opt))
    sec = struct.pack('<8sIIIIIIHHI', b'.text', 0x200, text_rva, 0x200, 0x200, 0, 0, 0, 0, 0xE0000060)
    hdr = bytes(dos) + coff + opt + sec
    hdr = hdr.ljust(0x200, b'\0')
    return hdr + bytes(text)

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'abitests'
    os.makedirs(out, exist_ok=True)
    files = {
        'hello.freebsd': make_elf('freebsd', 9),
        'hello.openbsd': make_elf('openbsd', 12),
        'hello.netbsd': make_elf('netbsd', 2),
        'hello.zircon': make_elf('zircon', 0, note='Fuchsia'),
        'hello.darwin': make_macho(),
        'hello.windows.exe': make_pe(),
    }
    for n, b in files.items():
        p = os.path.join(out, n)
        open(p, 'wb').write(b)
        os.chmod(p, 0o755)
    open(os.path.join(out, 'run.sh'), 'w').write('''#!/bin/sh
# run every foreign-ABI test program; each prints "hello from <abi>" and exits 0
d=$(dirname "$0"); fail=0
for abi in freebsd openbsd netbsd darwin zircon windows.exe; do
  f=$d/hello.$abi
  out=$("$f" 2>&1); rc=$?
  case "$out" in *"hello from "*) [ $rc = 0 ] && echo "PASS $abi" || { echo "FAIL $abi (exit $rc)"; fail=1; } ;; *) echo "FAIL $abi ($out)"; fail=1 ;; esac
done
exit $fail
''')
    os.chmod(os.path.join(out, 'run.sh'), 0o755)

if __name__ == '__main__':
    main()
