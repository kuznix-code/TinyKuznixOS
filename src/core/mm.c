/* TinyKuznixOS - frame pool, kernel heap, per-process address spaces (x86_64 4-level paging)
 *
 * The kernel is identity-mapped (first 4 GiB + RAM pool + framebuffer + firmware regions) in every address space.
 * User memory lives in two places: a small low window (0x200000-0x2000000, a hole in the identity map, used by
 * non-PIE images) and a large private high region (PML4 slot 1, 512 GiB) for PIE images, ld.so, mmap and stacks.
 * Each process has its own PML4; mappings are described by a sorted VMA array and filled lazily on page fault. */
#include "../tk.h"

#define P_PRESENT 1ULL
#define P_WRITE 2ULL
#define P_USER 4ULL
#define P_HUGE 0x80ULL
#define P_ADDR 0x000FFFFFFFFFF000ULL
#define P_DEV 0x200ULL   /* software bit: device memory (framebuffer), never freed or copied */

/* ================= frame pool ================= */
/* Frames come from a free list (pages that have been freed) or, when that is empty, from "untouched" regions that
 * are handed out in ascending order. Regions are never walked at boot, so any amount of RAM initialises instantly. */
#define MAXREG 64
static void *free_head;
static u64 nfree, ntotal;
static struct { u64 next, end; } reg[MAXREG];
static int nreg, curreg;

/* ================= kernel heap (first-fit with coalescing) ================= */
struct hb { u64 sz, psz; }; /* sz: payload size | bit0 = free; psz: previous block payload size (0 = first) */
struct fnode { struct fnode *next, *prev; };
#define HDR 16
static u8 *heap_lo, *heap_hi;
static struct fnode *flist;
static u64 heap_free_bytes, heap_total_bytes;

static inline u64 bsz(struct hb *b) { return b->sz & ~1ULL; }
static inline int bfree(struct hb *b) { return (int)(b->sz & 1); }
static inline struct fnode *bnode(struct hb *b) { return (struct fnode *)((u8 *)b + HDR); }
static inline struct hb *bof(void *p) { return (struct hb *)((u8 *)p - HDR); }
static inline struct hb *bnext(struct hb *b) {
    u8 *n = (u8 *)b + HDR + bsz(b);
    return n < heap_hi ? (struct hb *)n : NULL;
}
static void fl_push(struct hb *b) {
    struct fnode *n = bnode(b);
    n->prev = NULL;
    n->next = flist;
    if (flist) flist->prev = n;
    flist = n;
}
static void fl_del(struct hb *b) {
    struct fnode *n = bnode(b);
    if (n->prev) n->prev->next = n->next;
    else flist = n->next;
    if (n->next) n->next->prev = n->prev;
}

static void heap_init(u8 *base, u64 bytes) {
    heap_lo = base;
    heap_hi = base + bytes;
    struct hb *b = (struct hb *)base;
    b->sz = (bytes - HDR) | 1;
    b->psz = 0;
    flist = NULL;
    fl_push(b);
    heap_free_bytes = heap_total_bytes = bytes - HDR;
}

void *kmalloc(u64 n) {
    n = (n + 15) & ~15ULL;
    if (n < 16) n = 16;
    for (struct fnode *f = flist; f; f = f->next) {
        struct hb *b = (struct hb *)((u8 *)f - HDR);
        u64 s = bsz(b);
        if (s < n) continue;
        fl_del(b);
        if (s >= n + HDR + 16) {
            struct hb *r = (struct hb *)((u8 *)b + HDR + n);
            r->sz = (s - n - HDR) | 1;
            r->psz = n;
            struct hb *nn = bnext(r);
            if (nn) nn->psz = bsz(r);
            b->sz = n;
            fl_push(r);
            heap_free_bytes -= n + HDR;
        } else {
            b->sz = s;
            heap_free_bytes -= s;
        }
        return (u8 *)b + HDR;
    }
    return NULL;
}
void *kzalloc(u64 n) {
    void *p = kmalloc(n);
    if (p) memset(p, 0, n);
    return p;
}
void kfree(void *p) {
    if (!p) return;
    struct hb *b = bof(p);
    if (bfree(b)) panic("kfree: double free");
    heap_free_bytes += bsz(b);
    b->sz |= 1;
    struct hb *nx = bnext(b);
    if (nx && bfree(nx)) {
        fl_del(nx);
        b->sz = (bsz(b) + HDR + bsz(nx)) | 1;
        heap_free_bytes += HDR;
    }
    if (b->psz) {
        struct hb *pv = (struct hb *)((u8 *)b - HDR - b->psz);
        if (bfree(pv)) {
            fl_del(pv);
            pv->sz = (bsz(pv) + HDR + bsz(b)) | 1;
            heap_free_bytes += HDR;
            b = pv;
        }
    }
    nx = bnext(b);
    if (nx) nx->psz = bsz(b);
    fl_push(b);
}
void *krealloc(void *p, u64 n) {
    if (!p) return kmalloc(n);
    u64 old = bsz(bof(p));
    if (n <= old) return p;
    void *q = kmalloc(n);
    if (!q) return NULL;
    memcpy(q, p, old);
    kfree(p);
    return q;
}
u64 kheap_free(void) { return heap_free_bytes; }
u64 kheap_total(void) { return heap_total_bytes; }

void mm_init(u64 base, u64 pages) {
    /* the heap takes a contiguous chunk at the start of the main region: about 1/8, between 4 and 64 MiB */
    u64 hp = pages / 8;
    if (hp < 1024) hp = 1024;
    if (hp > 16384) hp = 16384;
    if (hp > pages / 2) hp = pages / 2;
    heap_init((u8 *)base, hp * PAGE);
    free_head = NULL;
    nreg = curreg = 0;
    reg[nreg].next = base + hp * PAGE;
    reg[nreg].end = base + pages * PAGE;
    nreg++;
    nfree = ntotal = pages - hp;
}

/* hand an additional free RAM region (page aligned) to the frame allocator */
void mm_add_region(u64 base, u64 pages) {
    if (!pages || nreg >= MAXREG) return;
    reg[nreg].next = base;
    reg[nreg].end = base + pages * PAGE;
    nreg++;
    nfree += pages;
    ntotal += pages;
}

void *page_alloc(void) {
    void **p = free_head;
    if (p) {
        free_head = *p;
    } else {
        while (curreg < nreg && reg[curreg].next >= reg[curreg].end) curreg++;
        if (curreg >= nreg) return NULL;
        p = (void **)reg[curreg].next;
        reg[curreg].next += PAGE;
    }
    nfree--;
    memset(p, 0, PAGE);
    return p;
}

/* n physically contiguous zeroed frames (only available from never-used region space; for early boot allocations) */
void *page_alloc_contig(u64 n) {
    for (int i = curreg; i < nreg; i++) {
        if (reg[i].end - reg[i].next < n * PAGE) continue;
        void *p = (void *)reg[i].next;
        reg[i].next += n * PAGE;
        nfree -= n;
        memset(p, 0, n * PAGE);
        return p;
    }
    return NULL;
}
void page_free(void *p) {
    *(void **)p = free_head;
    free_head = p;
    nfree++;
}
u64 mm_free_pages(void) { return nfree; }
/* Accounting: "total" is what the OS can use = frame pool + kernel heap + the images that were loaded into RAM (initrd, kernel);
 * "used" = allocated frames + allocated heap + those images. Firmware-reserved RAM and holes are neither (like Linux' MemTotal),
 * so used never includes memory the OS cannot hand out (this used to show ~900 MB "used" on machines with a lot of RAM). */
#define KIMAGE_BYTES (2ULL << 20)
static u64 image_bytes(void) { return KIMAGE_BYTES + (g_bi ? g_bi->initrd_size : 0); }
u64 mem_total_bytes(void) { return ntotal * PAGE + heap_total_bytes + image_bytes(); }
u64 mem_used_bytes(void) { return (ntotal - nfree) * PAGE + (heap_total_bytes - heap_free_bytes) + image_bytes(); }
u64 mem_free_bytes(void) { return nfree * PAGE + heap_free_bytes; }
u64 mm_total_pages(void) { return ntotal; }

/* ================= kernel page tables ================= */
u64 kernel_cr3;
static u64 *kpml4, *kpdpt;
static u64 *pd_of[512];

static u64 *get_pd(u64 gb) {
    if (gb >= 512) return NULL;
    if (!pd_of[gb]) {
        u64 *pd = page_alloc();
        if (!pd) panic("out of memory building page tables");
        pd_of[gb] = pd;
        kpdpt[gb] = (u64)pd | P_PRESENT | P_WRITE | P_USER;
    }
    return pd_of[gb];
}

/* identity-map [base, base+size) with 2 MiB supervisor pages, skipping the low user window */
static void map_identity(u64 base, u64 size) {
    u64 a = base & ~0x1FFFFFULL, e = (base + size + 0x1FFFFFULL) & ~0x1FFFFFULL;
    for (; a < e; a += 0x200000) {
        if (a >= ULOW_LO && a < ULOW_HI) continue;
        u64 *pd = get_pd(a >> 30);
        if (!pd) return;
        pd[(a >> 21) & 511] = a | P_PRESENT | P_WRITE | P_HUGE;
    }
}

void vm_init(struct bootinfo *bi) {
    kpml4 = page_alloc();
    kpdpt = page_alloc();
    if (!kpml4 || !kpdpt) panic("no memory for page tables");
    kpml4[0] = (u64)kpdpt | P_PRESENT | P_WRITE | P_USER;
    map_identity(0, 0x100000000ULL); /* first 4 GiB (includes LAPIC/IOAPIC and most MMIO) */
    map_identity(bi->pool_base, bi->pool_pages * PAGE);
    for (u32 i = 0; i < bi->nreg; i++) map_identity(bi->reg[i].base, bi->reg[i].pages * PAGE);
    map_identity(bi->fb_base, (u64)bi->fb_stride * bi->fb_h * 4);
    map_identity(bi->image_base, bi->image_size);
    map_identity((u64)bi->initrd - 98304, 98304 + bi->initrd_size); /* kernel stacks + initrd */
    extern void efi_map_runtime(void (*fn)(u64, u64));
    efi_map_runtime(map_identity);
    kernel_cr3 = (u64)kpml4;
    write_cr3(kernel_cr3);
    /* firmware mappings may be global (G=1) and survive a CR3 write on real CPUs/KVM: toggle CR4.PGE to flush them */
    u64 cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    if (cr4 & 0x80) {
        __asm__ volatile("mov %0,%%cr4" ::"r"(cr4 & ~0x80ULL) : "memory");
        __asm__ volatile("mov %0,%%cr4" ::"r"(cr4) : "memory");
    }
}

/* map an extra physical range (MMIO above 4 GiB, e.g. 64-bit PCI BARs) into the kernel identity map and every
 * existing address space; new address spaces copy the kernel PDPT, so it only needs to be done in kernel tables */
void vm_map_mmio(u64 base, u64 size) {
    u64 a = base & ~0x1FFFFFULL, e = (base + size + 0x1FFFFFULL) & ~0x1FFFFFULL;
    for (; a < e; a += 0x200000) {
        u64 gb = a >> 30;
        if (gb >= 512 || (gb >= (UHI_LO >> 30) && gb < (UHI_HI >> 30))) continue; /* would collide with user space */
        u64 *pd = get_pd(gb);
        if (!pd) return;
        u64 idx = (a >> 21) & 511;
        if (!(pd[idx] & P_PRESENT)) pd[idx] = a | P_PRESENT | P_WRITE | P_HUGE | (1ULL << 4) /* PCD */;
    }
    /* existing address spaces share the PD pages (their PDPT entries point at the same PDs) except for gb 0 and
     * newly created PDs: mirror the PDPT entries so already running processes see them too */
    extern void mm_sync_kernel_pdpt(void);
    mm_sync_kernel_pdpt();
    write_cr3(read_cr3());
}

/* ================= per-process address spaces ================= */
static struct mm *all_mms[NTASK + 8];
static void track_add(struct mm *m) {
    for (int i = 0; i < (int)(sizeof all_mms / sizeof *all_mms); i++)
        if (!all_mms[i]) { all_mms[i] = m; return; }
}
static void track_del(struct mm *m) {
    for (int i = 0; i < (int)(sizeof all_mms / sizeof *all_mms); i++)
        if (all_mms[i] == m) all_mms[i] = NULL;
}
void mm_sync_kernel_pdpt(void) {
    for (int i = 0; i < (int)(sizeof all_mms / sizeof *all_mms); i++) {
        struct mm *m = all_mms[i];
        if (!m) continue;
        for (int g = 1; g < 512; g++) {
            if (g >= (int)(UHI_LO >> 30) && g < (int)(UHI_HI >> 30)) continue;
            m->pdpt0[g] = kpdpt[g];
        }
    }
}

static u64 *ptable(u64 e) { return (u64 *)(e & P_ADDR); }

struct mm *mm_new(void) {
    struct mm *m = kzalloc(sizeof *m);
    if (!m) return NULL;
    m->refs = 1;
    m->cap = 16;
    m->vmas = kzalloc(sizeof(struct vma) * m->cap);
    m->pml4 = page_alloc();
    m->pdpt0 = page_alloc();
    m->pd0 = page_alloc();
    m->hi_pdpt = page_alloc();
    if (!m->vmas || !m->pml4 || !m->pdpt0 || !m->pd0 || !m->hi_pdpt) {
        mm_put(m);
        return NULL;
    }
    memcpy(m->pml4, kpml4, PAGE);
    memcpy(m->pdpt0, kpdpt, PAGE);
    memcpy(m->pd0, pd_of[0], PAGE); /* identity huge pages; slots 1..15 (user window) are empty */
    m->pdpt0[0] = (u64)m->pd0 | P_PRESENT | P_WRITE | P_USER;
    m->pml4[0] = (u64)m->pdpt0 | P_PRESENT | P_WRITE | P_USER;
    m->pml4[1] = (u64)m->hi_pdpt | P_PRESENT | P_WRITE | P_USER;
    track_add(m);
    return m;
}

struct mm *mm_get(struct mm *m) {
    if (m) m->refs++;
    return m;
}

static void free_pt_tree(u64 *pdpt) {
    for (int i = 0; i < 512; i++) {
        if (!(pdpt[i] & P_PRESENT)) continue;
        u64 *pd = ptable(pdpt[i]);
        for (int j = 0; j < 512; j++) {
            if (!(pd[j] & P_PRESENT)) continue;
            u64 *pt = ptable(pd[j]);
            for (int k = 0; k < 512; k++)
                if ((pt[k] & P_PRESENT) && !(pt[k] & P_DEV)) page_free((void *)(pt[k] & P_ADDR));
            page_free(pt);
        }
        page_free(pd);
    }
}

static void mm_destroy(struct mm *m) {
    if (read_cr3() == (u64)m->pml4) write_cr3(kernel_cr3);
    track_del(m);
    for (int i = 0; i < m->nvma; i++)
        if (m->vmas[i].ino && (m->vmas[i].flags & MAP_SHARED)) mm_sync(m, m->vmas[i].start, m->vmas[i].end);
    if (m->pd0)
        for (int i = 1; i < 16; i++) { /* low window page tables */
            if (!(m->pd0[i] & P_PRESENT) || (m->pd0[i] & P_HUGE)) continue;
            u64 *pt = ptable(m->pd0[i]);
            for (int k = 0; k < 512; k++)
                if ((pt[k] & P_PRESENT) && !(pt[k] & P_DEV)) page_free((void *)(pt[k] & P_ADDR));
            page_free(pt);
        }
    if (m->hi_pdpt) { free_pt_tree(m->hi_pdpt); page_free(m->hi_pdpt); }
    if (m->pd0) page_free(m->pd0);
    if (m->pdpt0) page_free(m->pdpt0);
    if (m->pml4) page_free(m->pml4);
    for (int i = 0; i < m->nvma; i++)
        if (m->vmas[i].ino) iput(m->vmas[i].ino);
    kfree(m->vmas);
    kfree(m);
}

void mm_put(struct mm *m) {
    if (m && --m->refs == 0) mm_destroy(m);
}

void mm_activate(struct mm *m) { write_cr3(m ? (u64)m->pml4 : kernel_cr3); }

static int in_low(u64 va) { return va >= ULOW_LO && va < ULOW_HI; }
static int in_high(u64 va) { return va >= UHI_LO && va < UHI_HI; }

static u64 *pte_get(struct mm *m, u64 va, int create) {
    if (in_low(va)) {
        u64 idx = va >> 21;
        if (!(m->pd0[idx] & P_PRESENT)) {
            if (!create) return NULL;
            u64 *pt = page_alloc();
            if (!pt) return NULL;
            m->pd0[idx] = (u64)pt | P_PRESENT | P_WRITE | P_USER;
        }
        return &ptable(m->pd0[idx])[(va >> 12) & 511];
    }
    if (!in_high(va)) return NULL;
    u64 *e = &m->hi_pdpt[(va >> 30) & 511];
    if (!(*e & P_PRESENT)) {
        if (!create) return NULL;
        u64 *pd = page_alloc();
        if (!pd) return NULL;
        *e = (u64)pd | P_PRESENT | P_WRITE | P_USER;
    }
    u64 *pd = ptable(*e);
    e = &pd[(va >> 21) & 511];
    if (!(*e & P_PRESENT)) {
        if (!create) return NULL;
        u64 *pt = page_alloc();
        if (!pt) return NULL;
        *e = (u64)pt | P_PRESENT | P_WRITE | P_USER;
    }
    return &ptable(*e)[(va >> 12) & 511];
}

/* ---- VMA array (sorted, non-overlapping) ---- */
static int vma_idx(struct mm *m, u64 va) { /* index of vma containing va, or -1 */
    int lo = 0, hi = m->nvma - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (va < m->vmas[mid].start) hi = mid - 1;
        else if (va >= m->vmas[mid].end) lo = mid + 1;
        else return mid;
    }
    return -1;
}
struct vma *mm_find_vma(struct mm *m, u64 va) {
    int i = vma_idx(m, va);
    return i < 0 ? NULL : &m->vmas[i];
}
static int vma_insert_at(struct mm *m, int pos, const struct vma *v) {
    if (m->nvma == m->cap) {
        if (m->cap >= 8192) return -ENOMEM;
        struct vma *nv = krealloc(m->vmas, sizeof(struct vma) * m->cap * 2);
        if (!nv) return -ENOMEM;
        m->vmas = nv;
        m->cap *= 2;
    }
    memmove(&m->vmas[pos + 1], &m->vmas[pos], sizeof(struct vma) * (m->nvma - pos));
    m->vmas[pos] = *v;
    m->nvma++;
    return 0;
}
static void vma_remove_at(struct mm *m, int pos) {
    memmove(&m->vmas[pos], &m->vmas[pos + 1], sizeof(struct vma) * (m->nvma - pos - 1));
    m->nvma--;
}

static void unmap_pages(struct mm *m, u64 lo, u64 hi);
/* MAP_SHARED file mappings are private copies of the file's pages; write the resident, writable ones back
 * (msync / munmap / exit) so changes reach the file like they do on Linux. */
void mm_sync(struct mm *m, u64 lo, u64 hi) {
    lo &= ~(PAGE - 1);
    hi = (hi + PAGE - 1) & ~(PAGE - 1);
    for (u64 va = lo; va < hi; va += PAGE) {
        struct vma *v = mm_find_vma(m, va);
        if (!v || !v->ino || !(v->flags & MAP_SHARED)) continue;
        u64 *pte = pte_get(m, va, 0);
        if (!pte || !(*pte & P_PRESENT) || !(*pte & P_WRITE)) continue;
        u64 rel = va - v->start;
        if (rel >= v->fsz) continue;
        u64 n = v->fsz - rel < PAGE ? v->fsz - rel : PAGE;
        u64 fo = v->off + rel;
        if (fo >= v->ino->size) continue;
        if (fo + n > v->ino->size) n = v->ino->size - fo;
        ino_write(v->ino, fo, (void *)(*pte & P_ADDR), n);
    }
}

static void unmap_pages(struct mm *m, u64 lo, u64 hi) {
    mm_sync(m, lo, hi);
    for (u64 va = lo; va < hi; va += PAGE) {
        u64 *pte = pte_get(m, va, 0);
        if (pte && (*pte & P_PRESENT)) {
            if (!(*pte & P_DEV)) page_free((void *)(*pte & P_ADDR));
            *pte = 0;
            if (m->rss) m->rss--;
            invlpg(va);
        }
    }
}

void mm_zap(struct mm *m, u64 lo, u64 hi) {
    lo &= ~(PAGE - 1);
    hi = (hi + PAGE - 1) & ~(PAGE - 1);
    for (u64 va = lo; va < hi; va += PAGE) {
        struct vma *v = mm_find_vma(m, va);
        if (!v || v->ino || (v->flags & MAP_SHARED)) continue; /* only private anonymous memory is discarded */
        u64 *pte = pte_get(m, va, 0);
        if (pte && (*pte & P_PRESENT)) {
            if (!(*pte & P_DEV)) page_free((void *)(*pte & P_ADDR));
            *pte = 0;
            if (m->rss) m->rss--;
            invlpg(va);
        }
    }
}

/* remove [lo,hi) from the VMA list, splitting partially covered ones; frees pages */
int mm_unmap(struct mm *m, u64 lo, u64 hi) {
    lo &= ~(PAGE - 1);
    hi = (hi + PAGE - 1) & ~(PAGE - 1);
    if (hi <= lo) return 0;
    for (int i = 0; i < m->nvma;) {
        struct vma *v = &m->vmas[i];
        if (v->end <= lo) { i++; continue; }
        if (v->start >= hi) break;
        u64 cs = v->start > lo ? v->start : lo, ce = v->end < hi ? v->end : hi;
        unmap_pages(m, cs, ce);
        if (cs > v->start && ce < v->end) { /* hole in the middle: split in two */
            struct vma right = *v;
            right.start = ce;
            if (right.ino) { right.off += ce - v->start; right.ino = iget(right.ino); }
            right.fsz = v->fsz > (ce - v->start) ? v->fsz - (ce - v->start) : 0;
            v->end = cs;
            if (v->fsz > v->end - v->start) v->fsz = v->end - v->start;
            if (vma_insert_at(m, i + 1, &right)) return -ENOMEM;
            i += 2;
        } else if (cs > v->start) { /* trim the tail */
            v->end = cs;
            if (v->fsz > v->end - v->start) v->fsz = v->end - v->start;
            i++;
        } else if (ce < v->end) { /* trim the head */
            u64 d = ce - v->start;
            v->start = ce;
            if (v->ino) v->off += d;
            v->fsz = v->fsz > d ? v->fsz - d : 0;
            i++;
        } else { /* fully covered */
            if (v->ino) iput(v->ino);
            vma_remove_at(m, i);
        }
    }
    return 0;
}

static int range_free(struct mm *m, u64 lo, u64 hi) {
    for (int i = 0; i < m->nvma; i++) {
        if (m->vmas[i].end <= lo) continue;
        if (m->vmas[i].start >= hi) break;
        return 0;
    }
    return 1;
}

static u64 find_gap(struct mm *m, u64 len, u64 from, u64 to) {
    u64 cur = from;
    for (int i = 0; i < m->nvma; i++) {
        struct vma *v = &m->vmas[i];
        if (v->end <= cur) continue;
        if (v->start >= to) break;
        if (v->start >= cur + len) return cur;
        if (v->end > cur) cur = v->end;
    }
    return cur + len <= to ? cur : 0;
}

/* create a mapping. addr==0 or !MAP_FIXED: choose a spot in the mmap area. */
int mm_map(struct mm *m, u64 addr, u64 len, u32 prot, u32 flags, struct inode *ino, u64 off, u64 fsz, u64 *out) {
    if (!len) return -EINVAL;
    len = (len + PAGE - 1) & ~(PAGE - 1);
    if (flags & MAP_FIXED) {
        if ((addr & (PAGE - 1)) || !((in_low(addr) && in_low(addr + len - 1)) || (in_high(addr) && in_high(addr + len - 1))))
            return -ENOMEM;
        if (flags & MAP_FIXED_NOREPLACE) {
            if (!range_free(m, addr, addr + len)) return -EEXIST;
        } else {
            int r = mm_unmap(m, addr, addr + len);
            if (r) return r;
        }
    } else {
        u64 hint = addr & ~(PAGE - 1);
        u64 a = 0;
        if (hint >= UMMAP_LO && hint + len <= UMMAP_HI && range_free(m, hint, hint + len)) a = hint;
        if (!a) a = find_gap(m, len, UMMAP_LO, UMMAP_HI);
        if (!a) return -ENOMEM;
        addr = a;
    }
    struct vma v = {addr, addr + len, prot, flags, ino ? iget(ino) : NULL, off, ino ? fsz : 0};
    int pos = 0;
    while (pos < m->nvma && m->vmas[pos].start < addr) pos++;
    /* merge with the previous anonymous mapping when compatible */
    if (!ino && pos > 0) {
        struct vma *p = &m->vmas[pos - 1];
        if (!p->ino && p->end == addr && p->prot == prot && p->flags == flags && !(flags & (VM_BRK | VM_STACK))) {
            p->end += len;
            if (out) *out = addr;
            return 0;
        }
    }
    int r = vma_insert_at(m, pos, &v);
    if (r) {
        if (ino) iput(ino);
        return r;
    }
    if (out) *out = addr;
    return 0;
}

int mm_protect(struct mm *m, u64 lo, u64 hi, u32 prot) {
    lo &= ~(PAGE - 1);
    hi = (hi + PAGE - 1) & ~(PAGE - 1);
    if (hi <= lo) return 0;
    /* the range must be fully mapped */
    u64 cur = lo;
    for (int i = 0; i < m->nvma && cur < hi; i++) {
        if (m->vmas[i].end <= cur) continue;
        if (m->vmas[i].start > cur) return -ENOMEM;
        cur = m->vmas[i].end;
    }
    if (cur < hi) return -ENOMEM;
    for (int i = 0; i < m->nvma; i++) {
        struct vma *v = &m->vmas[i];
        if (v->end <= lo) continue;
        if (v->start >= hi) break;
        u64 cs = v->start > lo ? v->start : lo, ce = v->end < hi ? v->end : hi;
        if (v->prot != prot) {
            if (cs > v->start) { /* split off the untouched head */
                struct vma head = *v;
                head.end = cs;
                if (head.fsz > head.end - head.start) head.fsz = head.end - head.start;
                if (head.ino) head.ino = iget(head.ino);
                u64 d = cs - v->start;
                v->start = cs;
                if (v->ino) v->off += d;
                v->fsz = v->fsz > d ? v->fsz - d : 0;
                if (vma_insert_at(m, i, &head)) return -ENOMEM;
                i++;
                v = &m->vmas[i];
            }
            if (ce < v->end) { /* split off the untouched tail */
                struct vma tail = *v;
                tail.start = ce;
                u64 d = ce - v->start;
                if (tail.ino) { tail.off += d; tail.ino = iget(tail.ino); }
                tail.fsz = v->fsz > d ? v->fsz - d : 0;
                v->end = ce;
                if (v->fsz > v->end - v->start) v->fsz = v->end - v->start;
                if (vma_insert_at(m, i + 1, &tail)) return -ENOMEM;
                v = &m->vmas[i];
            }
            v->prot = prot;
        }
        for (u64 va = cs; va < ce; va += PAGE) {
            u64 *pte = pte_get(m, va, 0);
            if (!pte || !(*pte & P_PRESENT)) continue;
            if (prot & PROT_WRITE) *pte |= P_WRITE;
            else *pte &= ~P_WRITE;
            invlpg(va);
        }
    }
    return 0;
}

/* brk heap: VMAs flagged VM_BRK starting at brk_start */
u64 mm_brk(struct mm *m, u64 nb) {
    if (!m->brk_start || nb < m->brk_start || nb > m->brk_limit) return m->brk;
    u64 bs = (m->brk_start + PAGE - 1) & ~(PAGE - 1);
    u64 old_end = (m->brk + PAGE - 1) & ~(PAGE - 1), new_end = (nb + PAGE - 1) & ~(PAGE - 1);
    if (old_end < bs) old_end = bs;
    if (new_end < bs) new_end = bs;
    if (new_end > old_end) {
        if (!range_free(m, old_end, new_end)) return m->brk;
        struct vma *v = old_end > bs ? mm_find_vma(m, old_end - 1) : NULL;
        if (v && (v->flags & VM_BRK) && v->end == old_end) v->end = new_end;
        else if (mm_map(m, old_end, new_end - old_end, PROT_READ | PROT_WRITE,
                        MAP_FIXED | MAP_PRIVATE | MAP_ANON | VM_BRK, NULL, 0, 0, NULL))
            return m->brk;
    } else if (new_end < old_end) {
        mm_unmap(m, new_end, old_end);
    }
    m->brk = nb;
    return nb;
}

/* demand paging. err = x86 page-fault error code (bit0 present, bit1 write). returns 0 if the access is now valid */
int mm_fault(struct mm *m, u64 va, u32 err) {
    if (!m) return -1;
    struct vma *v = mm_find_vma(m, va);
    if (!v || !(v->prot & (PROT_READ | PROT_WRITE | PROT_EXEC))) return -1;
    if ((err & 2) && !(v->prot & PROT_WRITE)) return -1;
    u64 *pte = pte_get(m, va, 1);
    if (!pte) return -2;
    if (*pte & P_PRESENT) {
        if ((v->prot & PROT_WRITE) && !(*pte & P_WRITE)) { *pte |= P_WRITE; invlpg(va); return 0; }
        return (err & 2) && !(*pte & P_WRITE) ? -1 : 0;
    }
    if (v->flags & MAP_DEVFB) { /* framebuffer: map the physical pages, uncached */
        u64 page = va & ~(PAGE - 1), ph = fb_phys() + v->off + (page - v->start);
        *pte = (ph & P_ADDR) | P_PRESENT | P_USER | P_WRITE | 0x18 | P_DEV;
        invlpg(page);
        return 0;
    }
    u8 *pg = page_alloc();
    if (!pg) return -2;
    u64 page = va & ~(PAGE - 1);
    if (v->ino && page - v->start < v->fsz) {
        u64 rel = page - v->start, n = v->fsz - rel;
        if (n > PAGE) n = PAGE;
        ino_read(v->ino, v->off + rel, pg, n);
    }
    *pte = (u64)pg | P_PRESENT | P_USER | ((v->prot & PROT_WRITE) ? P_WRITE : 0);
    m->rss++;
    invlpg(page);
    return 0;
}

/* copy an address space (eager copy of resident pages) */
struct mm *mm_fork(struct mm *old) {
    struct mm *m = mm_new();
    if (!m) return NULL;
    m->brk_start = old->brk_start; m->brk = old->brk; m->brk_limit = old->brk_limit;
    for (int i = 0; i < old->nvma; i++) {
        struct vma v = old->vmas[i];
        if (v.ino) { v.ino = iget(v.ino); v.flags = (v.flags & ~(u32)MAP_SHARED) | MAP_PRIVATE; }
        if (vma_insert_at(m, m->nvma, &v)) { mm_put(m); return NULL; }
        for (u64 va = v.start; va < v.end; va += PAGE) {
            u64 *spte = pte_get(old, va, 0);
            if (!spte || !(*spte & P_PRESENT) || (*spte & P_DEV)) continue;
            u64 *dpte = pte_get(m, va, 1);
            void *pg = dpte ? page_alloc() : NULL;
            if (!pg) { mm_put(m); return NULL; }
            memcpy(pg, (void *)(*spte & P_ADDR), PAGE);
            *dpte = (u64)pg | P_PRESENT | P_USER | (*spte & P_WRITE);
            m->rss++;
        }
    }
    return m;
}

/* resolve a user address of mm m to a kernel pointer (faulting the page in); NULL if not accessible */
void *mm_kptr(struct mm *m, u64 va, int write) {
    struct vma *v = mm_find_vma(m, va);
    if (!v) return NULL;
    if (write ? !(v->prot & PROT_WRITE) : !(v->prot & (PROT_READ | PROT_EXEC | PROT_WRITE))) return NULL;
    u64 *pte = pte_get(m, va, 1);
    if (!pte) return NULL;
    if (!(*pte & P_PRESENT)) {
        if (mm_fault(m, va, write ? 2 : 0)) return NULL;
        pte = pte_get(m, va, 0);
    }
    if (write && !(*pte & P_WRITE)) {
        if (mm_fault(m, va, 2)) return NULL;
    }
    return (u8 *)(*pte & P_ADDR) + (va & (PAGE - 1));
}

int mm_range_ok(struct mm *m, u64 va, u64 len, int write) {
    if (!m) return 0;
    if (!len) return 1;
    if (va + len < va) return 0;
    u64 cur = va, end = va + len;
    while (cur < end) {
        struct vma *v = mm_find_vma(m, cur);
        if (!v) return 0;
        if (write ? !(v->prot & PROT_WRITE) : !(v->prot & (PROT_READ | PROT_EXEC | PROT_WRITE))) return 0;
        cur = v->end;
    }
    return 1;
}

u64 mm_user_pages(struct mm *m) { return m ? m->rss : 0; }

/* ================= user memory access for the current task ================= */
int uaccess_ok(u64 p, u64 n, int write) { return mm_range_ok(current->mm, p, n, write); }

int copy_from_user(void *dst, u64 usrc, u64 n) {
    if (!n) return 0;
    if (!mm_range_ok(current->mm, usrc, n, 0)) return -EFAULT;
    memcpy(dst, (void *)usrc, n); /* in-VMA pages not yet present are demand-filled by the fault handler */
    return 0;
}
int copy_to_user(u64 udst, const void *src, u64 n) {
    if (!n) return 0;
    if (!mm_range_ok(current->mm, udst, n, 1)) return -EFAULT;
    memcpy((void *)udst, src, n);
    return 0;
}
s64 strncpy_from_user(char *dst, u64 usrc, u64 max) {
    for (u64 i = 0; i < max; i++) {
        if ((i == 0 || ((usrc + i) & (PAGE - 1)) == 0) && !mm_range_ok(current->mm, usrc + i, 1, 0)) return -EFAULT;
        char c = *(const char *)(usrc + i);
        dst[i] = c;
        if (!c) return (s64)i;
    }
    return -ENAMETOOLONG;
}
