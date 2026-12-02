// Lua allocator for the PSP: blocks up to SLAB_MAX bytes come from per-size-class slab pages, the rest from malloc.
//
// newlib's malloc (old dlmalloc) got very slow under Lua's churn of small objects (table nodes, closures, strings):
// profiling EMUUROM in PPSSPP showed 46% of all CPU time inside _malloc_r and a 10 s (25 s on the PSP) stall while
// the cart built its world. Lua passes the old block size to its allocator, so the slabs need no per-block header:
// the size class comes from the size, the page from the address (pages are SLAB_PAGE-aligned). Everything is O(1).
// A page that becomes empty goes back to malloc (one empty page per class is kept to avoid churn), so memory a cart
// frees in one size can still be used for another. Lua runs on the main thread only: no locking.

#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <stdint.h>

#define SLAB_PAGE 16384
#define SLAB_SMALL 512             // classes every 8 bytes up to here (most Lua objects, small node arrays)
#define SLAB_MAX 2048              // then every 64 bytes up to here (table node arrays of 32-64 nodes, buffers)
#define SLAB_CLASSES (SLAB_SMALL / 8 + (SLAB_MAX - SLAB_SMALL) / 64)
#define SLAB_HDR 32

typedef struct SlabPage {
	struct SlabPage *next, *prev;   // in its class's list of pages with free slots
	void* free;                     // freed blocks (singly linked through their first word)
	uint16_t used, cap, cls, bump;  // blocks in use, blocks per page, class, next never-used block
	uint16_t size;                  // block size
} SlabPage;
_Static_assert(sizeof(SlabPage) <= SLAB_HDR, "slab header");

static SlabPage* partial[SLAB_CLASSES];   // pages with at least one free block
static SlabPage* spare[SLAB_CLASSES];     // one empty page per class, kept for reuse
static unsigned slab_pages;

unsigned psp_lua_slab_kb(void) { return slab_pages * (SLAB_PAGE / 1024); }

static inline int class_of(size_t n) {
	return n <= SLAB_SMALL ? (int)((n + 7) / 8) - 1 : SLAB_SMALL / 8 + (int)((n - SLAB_SMALL + 63) / 64) - 1;
}
static inline size_t class_size(int c) { return c < SLAB_SMALL / 8 ? (size_t)(c + 1) * 8 : SLAB_SMALL + (size_t)(c - SLAB_SMALL / 8 + 1) * 64; }

static void unlink_page(SlabPage* p) {
	if (p->prev) p->prev->next = p->next; else partial[p->cls] = p->next;
	if (p->next) p->next->prev = p->prev;
	p->next = p->prev = NULL;
}
static void push_page(SlabPage* p) {
	p->prev = NULL;
	p->next = partial[p->cls];
	if (p->next) p->next->prev = p;
	partial[p->cls] = p;
}

// give the cached empty pages back to malloc (before reporting a failed allocation)
static int release_spares(void) {
	int any = 0;
	for (int c = 0; c < SLAB_CLASSES; c++)
		if (spare[c]) { free(spare[c]); spare[c] = NULL; slab_pages--; any = 1; }
	return any;
}

static void* slab_alloc(int c) {
	SlabPage* p = partial[c];
	if (!p) {
		p = spare[c];
		if (p) spare[c] = NULL;
		else {
			p = (SlabPage*)memalign(SLAB_PAGE, SLAB_PAGE);
			if (!p && release_spares()) p = (SlabPage*)memalign(SLAB_PAGE, SLAB_PAGE);
			if (!p) return NULL;
			slab_pages++;
		}
		size_t sz = class_size(c);
		p->size = (uint16_t)sz;
		p->free = NULL;
		p->used = 0;
		p->cls = (uint16_t)c;
		p->cap = (uint16_t)((SLAB_PAGE - SLAB_HDR) / sz);
		p->bump = 0;
		push_page(p);
	}
	void* b;
	if (p->free) {
		b = p->free;
		p->free = *(void**)b;
	} else {
		b = (char*)p + SLAB_HDR + (size_t)p->bump * p->size;
		p->bump++;
	}
	if (++p->used == p->cap) unlink_page(p);
	return b;
}

static void slab_free(void* b) {
	SlabPage* p = (SlabPage*)((uintptr_t)b & ~(uintptr_t)(SLAB_PAGE - 1));
	*(void**)b = p->free;
	p->free = b;
	if (p->used-- == p->cap) push_page(p);   // was full: has a free block again
	if (p->used == 0 && (partial[p->cls] != p || p->next)) {
		// empty and not the class's only page: keep one spare, give the rest back
		unlink_page(p);
		if (!spare[p->cls]) spare[p->cls] = p;
		else { free(p); slab_pages--; }
	}
}

static void* big_realloc(void* ptr, size_t nsize) {
	void* n = realloc(ptr, nsize);
	if (!n && release_spares()) n = realloc(ptr, nsize);
	return n;
}

void* psp_lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
	(void)ud;
	int oc = ptr && osize <= SLAB_MAX ? class_of(osize) : -1;   // osize is the block's size only when ptr != NULL
	if (nsize == 0) {
		if (oc >= 0) slab_free(ptr);
		else free(ptr);
		return NULL;
	}
	int nc = nsize <= SLAB_MAX ? class_of(nsize) : -1;
	if (!ptr) return nc >= 0 ? slab_alloc(nc) : big_realloc(NULL, nsize);
	if (oc >= 0 && oc == nc) return ptr;
	if (oc < 0 && nc < 0) {
		void* n = big_realloc(ptr, nsize);
		return n ? n : (nsize <= osize ? ptr : NULL);   // shrinking cannot fail
	}
	void* n = nc >= 0 ? slab_alloc(nc) : big_realloc(NULL, nsize);
	if (!n) return nsize <= osize ? ptr : NULL;
	memcpy(n, ptr, osize < nsize ? osize : nsize);
	if (oc >= 0) slab_free(ptr);
	else free(ptr);
	return n;
}
