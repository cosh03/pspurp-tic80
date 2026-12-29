// Host test for psp/lua_alloc.c (32-bit: SlabPage header assumes 4-byte pointers):
//   gcc -m32 -O1 -Wall -I psp -o /tmp/lua_alloc_test test/lua_alloc_test.c && /tmp/lua_alloc_test
// OOM paths (memalign made to fail: malloc fallback, slab map), chunk packing/return to malloc, and a random alloc/realloc/free stress with
// per-block fill patterns (a block handed out twice or freed into the wrong allocator shows as a pattern mismatch).
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
static int fail_memalign, n_memalign, n_free_chunks;
static void* t_memalign(size_t a, size_t n) { n_memalign++; return fail_memalign ? NULL : memalign(a, n); }
#define memalign t_memalign
#include "lua_alloc.c"
#undef memalign
static int bad;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); puts(""); bad = 1; } } while (0)

static void test_oom(void) {
	unsigned char* big = psp_lua_alloc(0, NULL, 0, 4096);
	for (int i = 0; i < 4096; i++) big[i] = (unsigned char)i;
	void* s = psp_lua_alloc(0, NULL, 0, 200);
	CHECK(is_slab(s) && !is_slab(big), "slab map: small %d big %d", is_slab(s), is_slab(big));
	fail_memalign = 1;
	static void* hold[8192]; int nh = 0;               // drain the free slab pages with 2 KB blocks
	while (nh < 8192 && (hold[nh] = psp_lua_alloc(0, NULL, 0, 2048)) && is_slab(hold[nh])) nh++;
	CHECK(nh < 8192 && hold[nh] && !is_slab(hold[nh]), "no malloc fallback once the slab pages ran out");
	nh++;
	unsigned char* r = psp_lua_alloc(0, big, 4096, 100);   // malloc block -> small, no slab page: stays on malloc
	CHECK(r && !is_slab(r), "big->small without a page: %p slab %d", (void*)r, r ? is_slab(r) : -1);
	for (int i = 0; r && i < 100; i++) if (r[i] != (unsigned char)i) { CHECK(0, "big->small lost data at %d", i); break; }
	void* r2 = psp_lua_alloc(0, s, 200, 40);           // slab -> smaller class without a page: stays in place
	CHECK(r2 == s, "slab shrink returned %p, want %p", r2, s);
	void* f = psp_lua_alloc(0, NULL, 0, 24);           // new small block, no page: malloc fallback
	CHECK(f && !is_slab(f), "small alloc without a page");
	fail_memalign = 0;
	void* g = psp_lua_alloc(0, f, 24, 32);             // malloc-held small block moves back to a slab page
	CHECK(g && is_slab(g), "small malloc block did not move to a slab page");
	psp_lua_alloc(0, g, 32, 0); psp_lua_alloc(0, r, 100, 0); psp_lua_alloc(0, r2, 40, 0);
	while (nh) { nh--; psp_lua_alloc(0, hold[nh], 2048, 0); }
}

// after freeing everything: each class used keeps its last page (pinning that page's chunk), plus one idle chunk
#define FREED_BOUND_KB(classes) ((unsigned)((classes) + 1) * CHUNK_PAGES * (SLAB_PAGE / 1024))
static void test_chunks(void) {
	static void* b[20000];
	unsigned kb0 = psp_lua_slab_kb(); int m0 = n_memalign;
	for (int i = 0; i < 20000; i++) b[i] = psp_lua_alloc(0, NULL, 0, 24);   // 20000 * 24 B = ~30 pages
	int calls = n_memalign - m0;
	CHECK(calls <= 5, "%d memalign calls for ~30 pages (want chunks of %d)", calls, CHUNK_PAGES);
	for (int i = 0; i < 20000; i++) psp_lua_alloc(0, b[i], 24, 0);
	CHECK(psp_lua_slab_kb() <= kb0 + FREED_BOUND_KB(1), "slab_kb %u after freeing all (was %u)", psp_lua_slab_kb(), kb0);
	for (int i = 0; i < 20000; i++) b[i] = psp_lua_alloc(0, NULL, 0, 1000);  // other class reuses the freed pages
	for (int i = 0; i < 20000; i++) psp_lua_alloc(0, b[i], 1000, 0);
	CHECK(psp_lua_slab_kb() <= kb0 + FREED_BOUND_KB(2), "slab_kb %u after class switch (was %u)", psp_lua_slab_kb(), kb0);
}

static unsigned rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }
static void fill(unsigned char* p, size_t n, unsigned tag) { for (size_t i = 0; i < n; i++) p[i] = (unsigned char)(tag + i * 7); }
static int ok(const unsigned char* p, size_t n, unsigned tag) { for (size_t i = 0; i < n; i++) if (p[i] != (unsigned char)(tag + i * 7)) return 0; return 1; }

static void test_stress(void) {
	enum { N = 3000 };
	static unsigned char* p[N]; static size_t sz[N]; static unsigned tag[N];
	for (int step = 0; step < 400000 && !bad; step++) {
		int i = rnd() % N;
		size_t ns = rnd() % 8 == 0 ? 2049 + rnd() % 6000 : 1 + rnd() % 2048;
		if (p[i]) CHECK(ok(p[i], sz[i], tag[i]), "block %d (%zu B) corrupted at step %d", i, sz[i], step);
		unsigned op = rnd() % 3;
		if (op == 0 && p[i]) { psp_lua_alloc(0, p[i], sz[i], 0); p[i] = NULL; continue; }
		if (!fail_memalign && step % 50000 == 25000) fail_memalign = 1;          // OOM windows
		else if (fail_memalign && step % 50000 == 30000) fail_memalign = 0;
		unsigned char* n = psp_lua_alloc(0, p[i], p[i] ? sz[i] : 0, ns);
		if (!n) continue;                                                        // OOM: old block unchanged
		size_t keep = p[i] ? (sz[i] < ns ? sz[i] : ns) : 0;
		if (keep) CHECK(ok(n, keep, tag[i]), "realloc %zu->%zu lost data at step %d", sz[i], ns, step);
		p[i] = n; sz[i] = ns; tag[i] = rnd(); fill(n, ns, tag[i]);
	}
	fail_memalign = 0;
	for (int i = 0; i < N; i++) if (p[i]) { CHECK(ok(p[i], sz[i], tag[i]), "block %d corrupted at end", i); psp_lua_alloc(0, p[i], sz[i], 0); }
	int used = 0; for (int c = 0; c < SLAB_CLASSES; c++) used += partial[c] != NULL;
	unsigned kb = psp_lua_slab_kb();
	CHECK(kb <= FREED_BOUND_KB(used), "slab_kb %u after stress (%d classes keep a page)", kb, used);
	release_spares();                                    // memory pressure: everything empty goes back to malloc
	CHECK(psp_lua_slab_kb() == 0, "slab_kb %u after release_spares (was %u, %d classes kept a page)", psp_lua_slab_kb(), kb, used);
}

int main(void) {
	test_oom(); test_chunks(); test_stress();
	(void)n_free_chunks;
	puts(bad ? "lua_alloc test FAILED" : "lua_alloc test ok");
	return bad;
}
