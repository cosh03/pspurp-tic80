// Sweeps only (-DBENCH_RAND): one portable math.random generator for the host runners and the PSP BENCH build
// (glibc random() and newlib rand() draw different sequences). Included by upstream/vendor/lua/lmathlib.c in our
// tree; build-host.sh force-includes it (-include) for the pristine upstream tree, which has no hook for it.
#pragma once
#if defined(BENCH_RAND)
static unsigned int bench_rand_state = 2463534242u;
static int __attribute__((unused)) bench_rand (void) {
  unsigned int x = bench_rand_state;
  x ^= x << 13; x ^= x >> 17; x ^= x << 5;
  bench_rand_state = x;
  return (int)(x & 0x7fffffffu);
}
#define l_rand()	bench_rand()
#define l_srand(x)	(bench_rand_state = (x) ? (unsigned int)(x) : 2463534242u)
#define L_RANDMAX	2147483647
#endif
