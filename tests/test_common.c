#include "../src/allo_order.h"
#include "allo.h"
#include "test_harness.h"

void test_alignment(void) {
  allo_t child;
  ALLO_ALIGNED_BUF(child_buf, 2048);
  assert(make_fixed_buf_allocator(&child, child_buf, 2048) == ALLO_OK);
  allo_t a;
  assert(make_arena_allocator(&a, &child, 1024) == ALLO_OK);
  void *p1 = allo_alloc(&a, 1);
  void *p2 = allo_alloc(&a, 1);
  assert(((uintptr_t)p1 % _Alignof(max_align_t)) == 0);
  assert(((uintptr_t)p2 % _Alignof(max_align_t)) == 0);
  assert((char *)p2 >= (char *)p1 + _Alignof(max_align_t));

  allo_destroy(&a);

  allo_t a2;
  char buffer[1024];
  // Align the external buffer to the allocator's public alignment guarantee.
  uintptr_t raw = (uintptr_t)buffer;
  uintptr_t aligned = (raw + _Alignof(max_align_t) - 1) &
                      ~((uintptr_t)_Alignof(max_align_t) - 1);
  size_t usable = sizeof(buffer) - (size_t)(aligned - raw);
  assert(make_fixed_buf_allocator(&a2, (void *)aligned, usable) == ALLO_OK);
  void *p1_b = allo_alloc(&a2, 1);
  void *p2_b = allo_alloc(&a2, 1);
  assert(((uintptr_t)p1_b % _Alignof(max_align_t)) == 0);
  assert(((uintptr_t)p2_b % _Alignof(max_align_t)) == 0);
  assert((char *)p2_b >= (char *)p1_b + _Alignof(max_align_t));
  allo_destroy(&a2);

  printf("Alignment test passed\n");
}

void test_zero_alloc(void) {
  ALLO_ALIGNED_BUF(c_buf, 2048);
  allo_t buf_all, arena_all, pool_all;
  assert(make_fixed_buf_allocator(&buf_all, c_buf, 2048) == ALLO_OK);
  assert(make_arena_allocator(&arena_all, &buf_all, 1024) == ALLO_OK);
  assert(make_pool_allocator(&pool_all, &buf_all, NULL, 64, 10) == ALLO_OK);

  // Behavior for 0 is now enforced to return NULL.
  assert(allo_alloc(&buf_all, 0) == NULL);
  assert(allo_alloc(&arena_all, 0) == NULL);
  assert(allo_alloc(&pool_all, 0) == NULL);

  // free(NULL) should be a safe no-op.
  allo_free(&buf_all, NULL, 0);
  allo_free(&arena_all, NULL, 0);
  allo_free(&pool_all, NULL, 0);

  allo_destroy(&pool_all);
  allo_destroy(&arena_all);
  allo_destroy(&buf_all);
  printf("Zero allocation test passed\n");
}

/* get_order() must agree with its definition around every power of two. */
void test_get_order(void) {
  printf("Testing get_order\n");
  assert(get_order(0) == 0);
  assert(get_order(1) == 0);
  for (int order = 1; order < (int)(sizeof(size_t) * 8) - 1; order++) {
    size_t size = (size_t)1 << order;
    assert(get_order(size) == order);
    assert(get_order(size + 1) == order + 1);
    if (order > 1)
      assert(get_order(size - 1) == order);
  }
  printf("get_order tests passed!\n");
}

int main(void) {
  test_get_order();
  test_alignment();
  test_zero_alloc();
  return 0;
}
