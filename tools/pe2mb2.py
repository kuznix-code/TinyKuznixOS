#!/usr/bin/env python3
"""pe2mb2.py in.exe out.bin [W H] - flatten a fixed-base PE into a multiboot2 kernel image (loaded as-is at its link base).

The PE headers (first page) are replaced by a multiboot2 header with address, entry and framebuffer tags, so GRUB
loads the file at the link base, zero-fills the BSS and jumps to the PE entry point in 32-bit protected mode."""
import struct, sys

LIMIT = 0x100000  # the BIOS image must end below 1 MiB past its base (the user window starts at 2 MiB)

def main():
    src, dst = sys.argv[1], sys.argv[2]
    w, h = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (1280, 800)
    d = open(src, 'rb').read()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    assert d[pe:pe + 4] == b'PE\0\0', 'not a PE file'
    nsec, = struct.unpack_from('<H', d, pe + 6)
    optsz, = struct.unpack_from('<H', d, pe + 20)
    opt = pe + 24
    assert struct.unpack_from('<H', d, opt)[0] == 0x20B, 'not PE32+'
    entry_rva, = struct.unpack_from('<I', d, opt + 16)
    base, = struct.unpack_from('<Q', d, opt + 24)
    size_of_image, = struct.unpack_from('<I', d, opt + 56)
    size_of_hdrs, = struct.unpack_from('<I', d, opt + 60)
    assert base < 1 << 32 and size_of_image <= LIMIT, 'image too large or based above 4 GiB (%#x, %#x)' % (base, size_of_image)
    img = bytearray()
    for i in range(nsec):
        o = opt + optsz + i * 40
        vsz, va, rsz, rptr = struct.unpack_from('<IIII', d, o + 8)
        n = min(vsz, rsz) if vsz else rsz
        if rsz == 0 or n == 0:
            continue
        if len(img) < va + n:
            img.extend(b'\0' * (va + n - len(img)))
        img[va:va + n] = d[rptr:rptr + n]
    if len(img) < 4096:
        img.extend(b'\0' * (4096 - len(img)))
    img = img[:]
    img[0:size_of_hdrs] = b'\0' * min(size_of_hdrs, len(img))
    # multiboot2 header at offset 0 (file offset 0 == load address)
    tags = struct.pack('<HHIIIII', 2, 0, 24, base, base, base + len(img), base + size_of_image)   # address
    tags += struct.pack('<HHII', 3, 0, 12, base + entry_rva) + b'\0' * 4                          # entry (padded to 8)
    tags += struct.pack('<HHIIII', 5, 0, 20, w, h, 32) + b'\0' * 4                                # framebuffer
    tags += struct.pack('<HHI', 6, 0, 8)                                                          # modules page-aligned
    tags += struct.pack('<HHI', 0, 0, 8)                                                          # end
    hdr_len = 16 + len(tags)
    magic = 0xE85250D6
    hdr = struct.pack('<IIII', magic, 0, hdr_len, (-(magic + 0 + hdr_len)) & 0xFFFFFFFF) + tags
    # header_addr (tag field) must be the header's own address = base + offset 0
    img[0:len(hdr)] = hdr
    open(dst, 'wb').write(img)
    print('pe2mb2: %s: base %#x entry %#x file %d bytes, memory %d bytes' % (dst, base, base + entry_rva, len(img), size_of_image))

main()
