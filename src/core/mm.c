/* TinyKuznixOS - physical frame pool + page tables (x86_64, 4-level, identity kernel map) */
#include "../tk.h"

#define P_PRESENT 1ULL
#define P_WRITE 2ULL
#define P_USER 4ULL
#define P_HUGE 0x80ULL

static void *free_head;
static u64 nfree, ntotal;

void mm_init(u64 base, u64 pages) {
    free_head = NULL;
    for (u64 i = pages; i-- > 0;) {
        void **p = (void **)(base + i * 4096);
        *p = free_head;
        free_head = p;
    }
    nfree = ntotal = pages;
}

void *page_alloc(void) {
    void **p = free_head;
    if (!p) return NULL;
    free_head = *p;
    nfree--;
    memset(p, 0, 4096);
    return p;
}
void page_free(void *p) {
    *(void **)p = free_head;
    free_head = p;
    nfree++;
}
u64 mm_free_pages(void) { return nfree; }
u64 mm_total_pages(void) { return ntotal; }

static u64 *pml4, *pdpt;
static u64 *pd_of[512];
static u64 *user_pt[16]; /* page tables for PDE 1..15 (first 32 MiB) */

static u64 *get_pd(u64 gb) {
    if (gb >= 512) return NULL;
    if (!pd_of[gb]) {
        u64 *pd = page_alloc();
        if (!pd) panic("out of memory building page tables");
        pd_of[gb] = pd;
        pdpt[gb] = (u64)pd | P_PRESENT | P_WRITE | P_USER;
    }
    return pd_of[gb];
}

/* identity-map [base, base+size) with 2 MiB supervisor pages */
static void map_identity(u64 base, u64 size) {
    u64 a = base & ~0x1FFFFFULL, e = (base + size + 0x1FFFFFULL) & ~0x1FFFFFULL;
    for (; a < e; a += 0x200000) {
        u64 *pd = get_pd(a >> 30);
        if (!pd) return;
        u64 idx = (a >> 21) & 511;
        if (a < USER_HI && a >= USER_LO) continue; /* user window is handled separately */
        pd[idx] = a | P_PRESENT | P_WRITE | P_HUGE;
    }
}

void vm_init(struct bootinfo *bi) {
    pml4 = page_alloc();
    pdpt = page_alloc();
    if (!pml4 || !pdpt) panic("no memory for page tables");
    pml4[0] = (u64)pdpt | P_PRESENT | P_WRITE | P_USER;
    map_identity(0, 0x100000000ULL); /* first 4 GiB */
    map_identity(bi->pool_base, bi->pool_pages * 4096);
    map_identity(bi->fb_base, (u64)bi->fb_stride * bi->fb_h * 4);
    map_identity(bi->image_base, bi->image_size);
    map_identity((u64)bi->initrd - 98304, 98304 + bi->initrd_size); /* kernel stacks + initrd */
    extern void efi_map_runtime(void (*fn)(u64, u64));
    efi_map_runtime(map_identity);
    u64 *pd0 = get_pd(0);
    for (int i = 1; i < 16; i++) {
        user_pt[i] = page_alloc();
        if (!user_pt[i]) panic("no memory for user page tables");
        pd0[i] = (u64)user_pt[i] | P_PRESENT | P_WRITE | P_USER;
    }
    __asm__ volatile("mov %0,%%cr3" ::"r"((u64)pml4) : "memory");
    /* firmware mappings may be global (G=1) and survive a CR3 write on real CPUs/KVM: toggle CR4.PGE to flush them */
    u64 cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    if (cr4 & 0x80) {
        __asm__ volatile("mov %0,%%cr4" ::"r"(cr4 & ~0x80ULL) : "memory");
        __asm__ volatile("mov %0,%%cr4" ::"r"(cr4) : "memory");
    }
}

static u64 *user_pte(u64 va) {
    if (va < USER_LO || va >= USER_HI) return NULL;
    u64 pdi = va >> 21;
    return &user_pt[pdi][(va >> 12) & 511];
}

int vm_map_user(u64 va) {
    u64 *pte = user_pte(va);
    if (!pte) return -1;
    if (*pte & P_PRESENT) return 0;
    void *pg = page_alloc();
    if (!pg) return -1;
    *pte = (u64)pg | P_PRESENT | P_WRITE | P_USER;
    __asm__ volatile("invlpg (%0)" ::"r"(va) : "memory");
    return 0;
}

int vm_is_mapped(u64 va) {
    u64 *pte = user_pte(va);
    return pte && (*pte & P_PRESENT);
}

void vm_unmap_range(u64 lo, u64 hi) {
    for (u64 va = lo & ~4095ULL; va < hi; va += 4096) {
        u64 *pte = user_pte(va);
        if (pte && (*pte & P_PRESENT)) {
            page_free((void *)(*pte & ~0xFFFULL));
            *pte = 0;
            __asm__ volatile("invlpg (%0)" ::"r"(va) : "memory");
        }
    }
}

void vm_unmap_all_user(void) { vm_unmap_range(USER_LO, USER_HI); }

u64 vm_user_pages(void) {
    u64 n = 0;
    for (u64 va = USER_LO; va < USER_HI; va += 4096) n += vm_is_mapped(va);
    return n;
}
