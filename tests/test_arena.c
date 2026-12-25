#include "allo.h"
#include "test_harness.h"

void test_arena_allocator(void) {
  allo_t child;
  ALLO_ALIGNED_BUF(buffer, 8192);
  assert(make_fixed_buf_allocator(&child, buffer, sizeof(buffer)) == ALLO_OK);
  allo_t a;
  assert(make_arena_allocator(&a, &child, 1024) == ALLO_OK);
  void *p1 = allo_alloc(&a, 100);
  assert(p1 != NULL);

  // Oversized requests must fail without overflowing the block header size.
  assert(allo_alloc(&a, SIZE_MAX) == NULL);

  void *p2 = allo_alloc(&a, 2000); // Should trigger new block
  assert(p2 != NULL);

  void *p3 = allo_alloc(&a, 500);
  assert(p3 != NULL);

  allo_destroy(&a);
  printf("Arena allocator test passed\n");
}

void test_arena_stress(void) {
  allo_t child;
  ALLO_ALIGNED_BUF(buffer, 256 * 1024);
  assert(make_fixed_buf_allocator(&child, buffer, sizeof(buffer)) == ALLO_OK);
  allo_t a;
  assert(make_arena_allocator(&a, &child, 1024) == ALLO_OK);
  void *pointers[5000];
  for (int i = 0; i < 5000; ++i) {
    pointers[i] = allo_alloc(&a, 16);
    assert(pointers[i] != NULL);
    memset(pointers[i], 0xFF, 16);
  }
  allo_destroy(&a);
  printf("Arena stress test passed\n");
}

void test_arena_validation(void) {
  printf("Testing Arena Allocator: Validation\n");
  allo_t a, child;
  ALLO_ALIGNED_BUF(buffer, 1024);
  assert(make_fixed_buf_allocator(&child, buffer, sizeof(buffer)) == ALLO_OK);

  assert(make_arena_allocator(NULL, &child, 1024) == ALLO_ERR_INVAL);
  assert(make_arena_allocator(&a, NULL, 1024) == ALLO_ERR_INVAL);
  assert(make_arena_allocator(&a, &child, 0) == ALLO_ERR_INVAL);

  allo_destroy(&child);
  printf("Arena validation tests passed!\n");
}

void test_arena_regression(void) {
  allo_t child;
  ALLO_ALIGNED_BUF(buffer, 8192);
  assert(make_fixed_buf_allocator(&child, buffer, sizeof(buffer)) == ALLO_OK);

  allo_t a;
  assert(make_arena_allocator(&a, &child, 1024) == ALLO_OK);

  // 1. Allocate a small block
  void *p1 = allo_alloc(&a, 100);
  assert(p1 != NULL);

  // 2. Allocate a large block (size > block_size)
  void *p2 = allo_alloc(&a, 2000);
  assert(p2 != NULL);

  // 3. Allocate a small block that triggers the creation of a new
  // standard-sized block.
  void *p3 = allo_alloc(&a, 1000);
  assert(p3 != NULL);

  // Check that all allocated blocks are correctly tracked in the allocator
  assert(allo_contains(&a, p1) == ALLO_CONTAINS_YES);
  assert(allo_contains(&a, p2) == ALLO_CONTAINS_YES);
  assert(allo_contains(&a, p3) == ALLO_CONTAINS_YES);

  allo_destroy(&a);
  printf("Arena regression test passed\n");
}

/* Shrinking a block that is not the last one must still poison its tail. */
void test_arena_shrink_poisoning(void) {
  printf("Testing Arena Allocator: Poisoning on shrink\n");
  static ALLO_ALIGNED_BUF(buffer, 4096);
  allo_t child, a;
  assert(make_fixed_buf_allocator(&child, buffer, sizeof(buffer)) == ALLO_OK);
  assert(make_arena_allocator(&a, &child, 1024) == ALLO_OK);
  unsigned char *p = allo_alloc(&a, 64);
  assert(p != NULL);
  assert(allo_alloc(&a, 16) != NULL);
  memset(p, 0x42, 64);

  unsigned char *q = allo_realloc(&a, p, 64, 8);
  assert(q == p && q[7] == 0x42);
#ifdef ALLO_TEST_POISONED
  assert(!ALLO_TEST_POISONED(q + 7));
  assert(ALLO_TEST_POISONED(q + 8));
  assert(ALLO_TEST_POISONED(q + 63));
#endif
  allo_destroy(&a);
  allo_destroy(&child);
  printf("Arena Allocator shrink poisoning tests passed!\n");
}

int main(void) {
  test_arena_shrink_poisoning();
  test_arena_validation();
  test_arena_allocator();
  test_arena_stress();
  test_arena_regression();
  return 0;
}
