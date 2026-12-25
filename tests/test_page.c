#include "allo.h"
#include "test_harness.h"
#include <unistd.h>

void test_page_allocator(void) {
  allo_t a;
  assert(make_page_allocator(&a) == ALLO_OK);
  void *p1 = allo_alloc(&a, 100);
  assert(((uintptr_t)p1 % _Alignof(max_align_t)) == 0);
  memset(p1, 0xAA, 100);

  void *p2 = allo_alloc(&a, 5000); // Usually > 1 page
  assert(p2 != NULL);
  assert(p2 != p1);
  memset(p2, 0xBB, 5000);

  allo_free(&a, p1, 100);
  allo_free(&a, p2, 5000);
  allo_destroy(&a);
  printf("Page allocator test passed\n");
}

void test_page_validation(void) {
  printf("Testing Page Allocator: Validation\n");
  assert(make_page_allocator(NULL) == ALLO_ERR_INVAL);
  printf("Page validation tests passed!\n");
}

void test_page_registry_growth(void) {
  printf("Testing Page Allocator: Registry growth\n");
  allo_t a;
  assert(make_page_allocator(&a) == ALLO_OK);

  // Each allocation gets its own page, forcing the internal registry to grow
  // repeatedly (its initial capacity is page_size / sizeof(entry) entries).
  enum { N = 1000 };
  unsigned char *ptrs[N];
  for (int i = 0; i < N; i++) {
    ptrs[i] = allo_alloc(&a, 100);
    assert(ptrs[i] != NULL);
    ptrs[i][0] = (unsigned char)i;
    ptrs[i][99] = (unsigned char)(i * 3);
  }
  for (int i = 0; i < N; i++) {
    assert(ptrs[i][0] == (unsigned char)i);
    assert(ptrs[i][99] == (unsigned char)(i * 3));
    assert(allo_contains(&a, ptrs[i]) == ALLO_CONTAINS_YES);
  }

  // Resize one allocation across several pages after the registry has moved.
  size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
  assert(page_size >= 4096);
  size_t big_size = 3 * page_size;
  unsigned char *big = allo_realloc(&a, ptrs[N / 2], 100, big_size);
  assert(big != NULL);
  assert(big[0] == (unsigned char)(N / 2));
  assert(allo_contains(&a, big) == ALLO_CONTAINS_YES);
  ptrs[N / 2] = big;
  big[big_size - 1] = 0xEE;

  for (int i = 0; i < N; i++) {
    allo_free(&a, ptrs[i], i == N / 2 ? big_size : 100);
    assert(allo_contains(&a, ptrs[i]) == ALLO_CONTAINS_NO);
  }

  allo_destroy(&a);
  printf("Registry growth tests passed!\n");
}

int main(void) {
  test_page_validation();
  test_page_allocator();
  test_page_registry_growth();
  return 0;
}
