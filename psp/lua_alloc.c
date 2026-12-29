// Lua allocator for the PSP: blocks up to SLAB_MAX bytes come from per-size-class slab pages, the rest from malloc.
//
// newlib's malloc (old dlmalloc) got very slow under Lua's churn of small objects (table nodes, closures, strings):
// profiling EMUUROM in PPSSPP showed 46% of all CPU time inside _malloc_r and a 10 s (25 s on the PSP) stall while
// the cart built its world. Lua passes the old block size to its allocator, so the slabs need no per-block header:
// the size class comes from the size, the page from the address (pages are SLAB_PAGE-aligned). Everything is O(1).
// Pages come in chunks (see CHUNK_PAGES). A page that becomes empty goes back to its chunk (any class can reuse it); a
// chunk whose pages are all empty goes back to malloc (one is kept to avoid churn), so memory a cart frees in one size can still be used for another. Lua runs on the main thread only: no locking.

#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <stdint.h>

#define SLAB_PAGE 16384
#define SLAB_SMALL 512             // classes every 8 bytes up to here (most Lua objects, small node arrays)
#define SLAB_MAX 2048              // then every 64 bytes up to here (table node arrays of 32-64 nodes, buffers)
#define SLAB_CLASSES (SLAB_SMALL / 8 + (SLAB_MAX - SLAB_SMALL) / 64)
#define SLAB_HDR 32

struct Chunk;
typedef struct SlabPage {
	struct SlabPage *next, *prev;   // in its class's list of pages with free slots, or (next) in its chunk's free pages
	void* free;                     // freed blocks (singly linked through their first word)
	struct Chunk* chunk;            // the malloc block this page belongs to
	uint16_t used, cap, cls, bump;  // blocks in use, blocks per page, class, next never-used block
	uint16_t size;                  // block size
} SlabPage;
_Static_assert(sizeof(SlabPage) <= SLAB_HDR, "slab header");

// Pages come from malloc in chunks of CHUNK_PAGES. One memalign(SLAB_PAGE, SLAB_PAGE) per page wasted about as much as
// it used: the page's malloc header sits just below the aligned address, so the next 16 KB-aligned page starts 16 KB
// later and the gap between them is only good for other (smaller) mallocs. mctic (PPSSPP, 2026-12-11) died with
// "not enough memory" at 27 MB used of a 52 MB arena, slab 20 MB. A chunk loses at most one page of alignment.
#define CHUNK_PAGES 8
typedef struct Chunk {
	struct Chunk* next;
	char* base;                     // first page (SLAB_PAGE-aligned)
	SlabPage* free;                 // its empty pages (linked through next)
	uint16_t pages, nfree;          // pages in the chunk, empty ones
} Chunk;

static SlabPage* partial[SLAB_CLASSES];   // pages with at least one free block
static Chunk* chunks;
static Chunk* idle;                       // one chunk whose pages are all empty, kept to avoid malloc churn
static unsigned slab_pages;

unsigned psp_lua_slab_kb(void) { return slab_pages * (SLAB_PAGE / 1024); }

static inline int class_of(size_t n) {
	return n <= SLAB_SMALL ? (int)((n + 7) / 8) - 1 : SLAB_SMALL / 8 + (int)((n - SLAB_SMALL + 63) / 64) - 1;
}
static inline size_t class_size(int c) { return c < SLAB_SMALL / 8 ? (size_t)(c + 1) * 8 : SLAB_SMALL + (size_t)(c - SLAB_SMALL / 8 + 1) * 64; }

static void list_unlink(SlabPage** head, SlabPage* p) {
	if (p->prev) p->prev->next = p->next; else *head = p->next;
	if (p->next) p->next->prev = p->prev;
	p->next = p->prev = NULL;
}
static void list_push(SlabPage** head, SlabPage* p) {
	p->prev = NULL;
	p->next = *head;
	if (p->next) p->next->prev = p;
	*head = p;
}
static void unlink_page(SlabPage* p) { list_unlink(&partial[p->cls], p); }
static void push_page(SlabPage* p) { list_push(&partial[p->cls], p); }

// Which 16 KB address pages are slab pages (one bit each over the 32-bit address space: 32 KB). With it a block's home
// comes from its address, not its size, so a small block may also live on malloc: when no slab page can be had
// (a heap of free fragments < 32 KB cannot give a 16 KB-aligned page) small allocations fall back to malloc.
static uint32_t slab_map[(1u << (32 - 14)) / 32];
_Static_assert(SLAB_PAGE == 1 << 14, "slab_map assumes 16 KB pages");
static inline int is_slab(const void* b) {
	uintptr_t i = (uintptr_t)b >> 14;
	return (int)(slab_map[i >> 5] >> (i & 31) & 1);
}
static void map_chunk(const Chunk* c, int on) {
	for (unsigned k = 0; k < c->pages; k++) {
		uintptr_t i = ((uintptr_t)c->base >> 14) + k;
		if (on) slab_map[i >> 5] |= 1u << (i & 31);
		else slab_map[i >> 5] &= ~(1u << (i & 31));
	}
}

static void free_chunk(Chunk* c) {
	map_chunk(c, 0);
	for (Chunk** q = &chunks; *q; q = &(*q)->next) if (*q == c) { *q = c->next; break; }
	if (idle == c) idle = NULL;
	slab_pages -= c->pages;
	free(c->base);
	free(c);
}

static void page_empty(SlabPage* p);

// before reporting a failed allocation: the empty page each class keeps goes back to its chunk, then every chunk
// left empty (and the cached idle one) goes back to malloc
static int release_spares(void) {
	unsigned before = slab_pages;
	for (int c = 0; c < SLAB_CLASSES; c++) {
		SlabPage* p = partial[c];
		if (p && p->used == 0 && !p->next) { unlink_page(p); page_empty(p); }
	}
	if (idle) free_chunk(idle);
	return slab_pages < before;
}

static int add_chunk(unsigned n) {
	Chunk* c = (Chunk*)malloc(sizeof(Chunk));
	if (!c) return 0;
	c->base = (char*)memalign(SLAB_PAGE, (size_t)n * SLAB_PAGE);
	if (!c->base) { free(c); return 0; }
	c->pages = c->nfree = (uint16_t)n;
	c->free = NULL;
	c->next = chunks;
	chunks = c;
	for (unsigned i = n; i-- > 0;) {
		SlabPage* p = (SlabPage*)(c->base + (size_t)i * SLAB_PAGE);
		p->chunk = c;
		p->next = c->free;
		c->free = p;
	}
	slab_pages += n;
	map_chunk(c, 1);
	return 1;
}

// An empty page from the fullest chunk that has one, so live pages pack into few chunks and the others can empty
// out and go back to malloc (a linear scan, but only once per new page: every 16 KB of small allocations).
static Chunk* fullest_with_free(void) {
	Chunk* best = NULL;
	for (Chunk* c = chunks; c; c = c->next)
		if (c->nfree && (!best || c->nfree < best->nfree || (best == idle && c != idle))) best = c;
	return best;
}

static SlabPage* new_page(void) {
	Chunk* c = fullest_with_free();
	// a full chunk; low on memory: a single page (the old cost, but it still fits where a chunk does not)
	if (!c && (add_chunk(CHUNK_PAGES) || add_chunk(1) || (release_spares() && add_chunk(1)))) c = chunks;
	if (!c) return NULL;
	SlabPage* p = c->free;
	c->free = p->next;
	if (c->nfree-- == c->pages && idle == c) idle = NULL;
	return p;
}

static void page_empty(SlabPage* p) {
	Chunk* c = p->chunk;
	p->next = c->free;
	c->free = p;
	if (++c->nfree == c->pages) {
		if (!idle) idle = c;
		else free_chunk(c);
	}
}

static void* slab_alloc(int c) {
	SlabPage* p = partial[c];
	if (!p) {
		p = new_page();
		if (!p) return NULL;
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
		// empty and not the class's only page: back to its chunk, where any class can take it
		unlink_page(p);
		page_empty(p);
	}
}

static void* big_realloc(void* ptr, size_t nsize) {
	void* n = realloc(ptr, nsize);
	if (!n && release_spares()) n = realloc(ptr, nsize);
	return n;
}

void* psp_lua_alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
	(void)ud;
	int os = ptr && is_slab(ptr);   // the block lives on a slab page (then osize <= SLAB_MAX), else on malloc
	if (nsize == 0) {
		if (os) slab_free(ptr);
		else free(ptr);
		return NULL;
	}
	int nc = nsize <= SLAB_MAX ? class_of(nsize) : -1;
	if (os && nc == class_of(osize)) return ptr;
	if (ptr && !os && nc < 0) {
		void* n = big_realloc(ptr, nsize);
		return n ? n : (nsize <= osize ? ptr : NULL);   // shrinking cannot fail
	}
	void* n = nc >= 0 ? slab_alloc(nc) : big_realloc(NULL, nsize);
	if (!n) {
		// No slab page (or no memory): a malloc block stays on malloc, a shrinking slab block stays where it is,
		// a new small block falls back to malloc. NULL makes Lua run a full GC and retry, then raise a memory error.
		if (ptr && !os) {
			n = big_realloc(ptr, nsize);
			return n ? n : (nsize <= osize ? ptr : NULL);
		}
		if (os && nsize <= osize) return ptr;
		if (nc < 0 || !(n = big_realloc(NULL, nsize))) return NULL;
	}
	if (ptr) {
		memcpy(n, ptr, osize < nsize ? osize : nsize);
		if (os) slab_free(ptr);
		else free(ptr);
	}
	return n;
}
