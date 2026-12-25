#include "allo.h"
#include "test_harness.h"

#ifndef ALLO_FREESTANDING
  #include <sys/resource.h>
  #include <sys/wait.h>
  #include <unistd.h>
#endif


void test_gen_basic(void) {
  printf("Testing General-Purpose Allocator: Basic\n");
  allo_t gen;
  assert(make_gen_allocator(&gen) == ALLO_OK);

  // 1. Small Tier (Pools)
  void *p1 = allo_alloc(&gen, 64);
  assert(p1 != NULL);
  assert(allo_contains(&gen, p1) == ALLO_CONTAINS_YES);
  memset(p1, 0xAA, 64);

  // 2. Medium Tier (Buddy)
  void *p2 = allo_alloc(&gen, 64 * 1024);
  assert(p2 != NULL);
  assert(allo_contains(&gen, p2) == ALLO_CONTAINS_YES);
  memset(p2, 0xBB, 64 * 1024);

  // 3. Large Tier (Page)
  void *p3 = allo_alloc(&gen, 2 * 1024 * 1024);
  assert(p3 != NULL);
  assert(allo_contains(&gen, p3) == ALLO_CONTAINS_YES);
  memset(p3, 0xCC, 2 * 1024 * 1024);

  // Realloc cross-tier: Small -> Medium
  p1 = allo_realloc(&gen, p1, 64, 128 * 1024);
  assert(p1 != NULL);
  assert(((unsigned char *)p1)[0] == 0xAA);

  // Realloc cross-tier: Medium -> Large
  p2 = allo_realloc(&gen, p2, 64 * 1024, 4 * 1024 * 1024);
  assert(p2 != NULL);
  assert(((unsigned char *)p2)[0] == 0xBB);

  allo_free(&gen, p1, 128 * 1024);
  allo_free(&gen, p2, 4 * 1024 * 1024);
  allo_free(&gen, p3, 2 * 1024 * 1024);

  allo_destroy(&gen);
  printf("Basic Gen tests passed!\n");
}

void test_gen_realloc_same_tier(void) {
  printf("Testing General-Purpose Allocator: Same-Tier Realloc\n");
  allo_t gen;
  assert(make_gen_allocator(&gen) == ALLO_OK);

  // Pool realloc (same pool)
  void *p1 = allo_alloc(&gen, 10);
  memset(p1, 0x11, 10);
  p1 = allo_realloc(&gen, p1, 10, 15); // stays in 16b pool
  assert(p1 != NULL);
  assert(((unsigned char *)p1)[0] == 0x11);

  // Pool realloc (different pool)
  p1 = allo_realloc(&gen, p1, 15, 40); // 16b -> 64b pool
  assert(p1 != NULL);
  assert(((unsigned char *)p1)[0] == 0x11);

  // Buddy realloc
  void *p2 = allo_alloc(&gen, 4096);
  memset(p2, 0x22, 4096);
  p2 = allo_realloc(&gen, p2, 4096, 8192);
  assert(p2 != NULL);
  assert(((unsigned char *)p2)[0] == 0x22);

  allo_free(&gen, p1, 40);
  allo_free(&gen, p2, 8192);

  allo_destroy(&gen);
  printf("Same-tier realloc tests passed!\n");
}

void test_gen_small_spill(void) {
  printf("Testing General-Purpose Allocator: Small-tier spill\n");
  allo_t gen;
  assert(make_gen_allocator(&gen) == ALLO_OK);

  // The 16-byte pool holds 4096 blocks; the rest must spill to the buddy
  // tier instead of failing.
  enum { N = 5000 };
  unsigned char *ptrs[N];
  for (int i = 0; i < N; i++) {
    ptrs[i] = allo_alloc(&gen, 16);
    assert(ptrs[i] != NULL);
    ptrs[i][0] = (unsigned char)i;
    ptrs[i][15] = (unsigned char)(i * 7);
  }
  for (int i = 0; i < N; i++) {
    assert(ptrs[i][0] == (unsigned char)i);
    assert(ptrs[i][15] == (unsigned char)(i * 7));
    assert(allo_contains(&gen, ptrs[i]) == ALLO_CONTAINS_YES);
  }
  for (int i = 0; i < N; i++) {
    allo_free(&gen, ptrs[i], 16);
  }

  allo_destroy(&gen);
  printf("Small-tier spill tests passed!\n");
}

void test_gen_spill_realloc(void) {
  printf("Testing General-Purpose Allocator: Spilled realloc\n");
  allo_t gen;
  assert(make_gen_allocator(&gen) == ALLO_OK);

  enum { N = 4100 };
  unsigned char *ptrs[N];
  for (int i = 0; i < N; i++) {
    ptrs[i] = allo_alloc(&gen, 16);
    assert(ptrs[i] != NULL);
    memset(ptrs[i], 0x5A, 16);
  }

  // ptrs[N - 1] was served by the buddy tier. Move it into a pool that still
  // has room, then into the medium tier and back to a small allocation.
  unsigned char *p = ptrs[N - 1];
  p = allo_realloc(&gen, p, 16, 48);
  assert(p != NULL);
  for (int i = 0; i < 16; i++)
    assert(p[i] == 0x5A);

  p = allo_realloc(&gen, p, 48, 8192);
  assert(p != NULL);
  for (int i = 0; i < 16; i++)
    assert(p[i] == 0x5A);

  p = allo_realloc(&gen, p, 8192, 16);
  assert(p != NULL);
  for (int i = 0; i < 16; i++)
    assert(p[i] == 0x5A);
  ptrs[N - 1] = p;

  for (int i = 0; i < N; i++) {
    assert(ptrs[i][0] == 0x5A);
    allo_free(&gen, ptrs[i], 16);
  }

  allo_destroy(&gen);
  printf("Spilled realloc tests passed!\n");
}

void test_gen_medium_spill(void) {
  printf("Testing General-Purpose Allocator: Medium-tier spill\n");
  allo_t gen;
  assert(make_gen_allocator(&gen) == ALLO_OK);

  // The first buddy region is 16 MiB, so 20 allocations of 1 MiB cannot all
  // fit there; the remaining ones must be served by an added region.
  enum { N = 20 };
  const size_t size = 1024 * 1024UL;
  unsigned char *ptrs[N];
  for (int i = 0; i < N; i++) {
    ptrs[i] = allo_alloc(&gen, size);
    assert(ptrs[i] != NULL);
    ptrs[i][0] = (unsigned char)i;
    ptrs[i][size - 1] = (unsigned char)(i + 1);
  }
  for (int i = 0; i < N; i++) {
    assert(allo_contains(&gen, ptrs[i]) == ALLO_CONTAINS_YES);
    assert(ptrs[i][0] == (unsigned char)i);
    assert(ptrs[i][size - 1] == (unsigned char)(i + 1));
  }
  for (int i = 0; i < N; i++) {
    allo_free(&gen, ptrs[i], size);
  }

  allo_destroy(&gen);
  printf("Medium-tier spill tests passed!\n");
}

void test_gen_buddy_growth(void) {
  printf("Testing General-Purpose Allocator: Buddy growth\n");
  allo_t gen;
  assert(make_gen_allocator(&gen) == ALLO_OK);

  // Enough small objects to fill the first 16 MiB buddy region several times
  // over once the 16-byte pool is exhausted.
  enum { N = 600000 };
  unsigned char **ptrs = malloc(N * sizeof(*ptrs));
  assert(ptrs != NULL);
  for (int i = 0; i < N; i++) {
    ptrs[i] = allo_alloc(&gen, 16);
    assert(ptrs[i] != NULL);
    ptrs[i][0] = (unsigned char)i;
  }

  // Spilled objects must still be packed, not given one page each.
  uintptr_t a = (uintptr_t)ptrs[N - 2], b = (uintptr_t)ptrs[N - 1];
  assert((a < b ? b - a : a - b) < 4096);

  // A block living in an added region is resized and freed like any other.
  unsigned char *p = allo_realloc(&gen, ptrs[N - 1], 16, 8192);
  assert(p != NULL && p[0] == (unsigned char)(N - 1));
  p = allo_realloc(&gen, p, 8192, 4096);
  assert(p != NULL && p[0] == (unsigned char)(N - 1));
  assert(allo_contains(&gen, p) == ALLO_CONTAINS_YES);
  allo_free(&gen, p, 4096);

  for (int i = 0; i < N - 1; i++) {
    assert(ptrs[i][0] == (unsigned char)i);
    allo_free(&gen, ptrs[i], 16);
  }

  free(ptrs);
  allo_destroy(&gen);
  printf("Buddy growth tests passed!\n");
}

void test_gen_region_release(void) {
  printf("Testing General-Purpose Allocator: Empty region release\n");
  allo_t gen;
  assert(make_gen_allocator(&gen) == ALLO_OK);

  // 60 blocks of 1 MiB need three buddy regions (16, 32 and 64 MiB): 15 fit in
  // the first one, which also holds the pools, and 32 in the second.
  enum { N = 60, IN_SECOND = 20, IN_THIRD = N - 1 };
  const size_t size = 1024 * 1024UL;
  unsigned char *ptrs[N];

  // Freeing in both orders empties the second region either before or after the
  // third one.
  for (int round = 0; round < 2; round++) {
    for (int i = 0; i < N; i++) {
      ptrs[i] = allo_alloc(&gen, size);
      assert(ptrs[i] != NULL);
      ptrs[i][0] = (unsigned char)i;
    }
    for (int i = 0; i < N; i++) {
      int j = round == 0 ? i : N - 1 - i;
      assert(ptrs[j][0] == (unsigned char)j);
      allo_free(&gen, ptrs[j], size);
    }

    // The third region went back to the OS, one empty region is kept spare.
    assert(allo_contains(&gen, ptrs[IN_THIRD]) == ALLO_CONTAINS_NO);
    assert(allo_contains(&gen, ptrs[IN_SECOND]) == ALLO_CONTAINS_YES);
  }

  // A region emptied by a realloc that moves the block away is released too.
  for (int i = 0; i < N; i++) {
    ptrs[i] = allo_alloc(&gen, size);
    assert(ptrs[i] != NULL);
  }
  for (int i = 0; i < IN_THIRD; i++) {
    allo_free(&gen, ptrs[i], size);
  }
  // Only the last block is left in the third region: move it to a pool.
  unsigned char *old = ptrs[IN_THIRD];
  unsigned char *moved = allo_realloc(&gen, old, size, 16);
  assert(moved != NULL);
  assert(allo_contains(&gen, old) == ALLO_CONTAINS_NO);
  allo_free(&gen, moved, 16);

  allo_destroy(&gen);
  printf("Empty region release tests passed!\n");
}

#ifndef ALLO_FREESTANDING
void test_gen_init_failure(void) {
  pid_t pid = fork();
  assert(pid >= 0);
  if (pid == 0) {
    FILE *statm = fopen("/proc/self/statm", "r");
    unsigned long virtual_pages;
    if (!statm || fscanf(statm, "%lu", &virtual_pages) != 1)
      _exit(2);
    fclose(statm);
    rlim_t limit = (rlim_t)virtual_pages * (rlim_t)sysconf(_SC_PAGESIZE) +
                   8 * 1024 * 1024;
    struct rlimit address_space_limit = {limit, limit};
    if (setrlimit(RLIMIT_AS, &address_space_limit) != 0)
      _exit(3);

    allo_t gen;
    _exit(make_gen_allocator(&gen) == ALLO_ERR_NOMEM ? 0 : 1);
  }
  int status;
  assert(waitpid(pid, &status, 0) == pid);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
#endif


int main(void) {
  test_gen_basic();
  test_gen_realloc_same_tier();
  test_gen_small_spill();
  test_gen_spill_realloc();
  test_gen_medium_spill();
  test_gen_buddy_growth();
  test_gen_region_release();
#ifndef ALLO_FREESTANDING
  test_gen_init_failure();
#endif
}
