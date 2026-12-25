#ifndef ALLO_ORDER_H
#define ALLO_ORDER_H

#include <stddef.h>

/* Internal: smallest `order` such that (1 << order) >= size.
 * Define ALLO_NO_BUILTINS to exercise the portable path on GCC and Clang. */
static inline int get_order(size_t size) {
  if (size <= 1)
    return 0;
#if (defined(__GNUC__) || defined(__clang__)) && !defined(ALLO_NO_BUILTINS)
  if (sizeof(size_t) == sizeof(unsigned long long)) {
    return (int)(64 - __builtin_clzll((unsigned long long)size - 1));
  } else {
    return (int)(32 - __builtin_clz((unsigned int)size - 1));
  }
#else
  // Portable fallback for other compilers
  size_t val = size - 1;
  int order = 0;
  if (sizeof(size_t) == 8) {
    if (val & 0xFFFFFFFF00000000ULL) {
      val >>= 32;
      order += 32;
    }
  }
  if (val & 0xFFFF0000U) {
    val >>= 16;
    order += 16;
  }
  if (val & 0xFF00U) {
    val >>= 8;
    order += 8;
  }
  if (val & 0xF0U) {
    val >>= 4;
    order += 4;
  }
  if (val & 0xCU) {
    val >>= 2;
    order += 2;
  }
  if (val & 0x2U) {
    val >>= 1;
    order += 1;
  }
  if (val & 0x1U) {
    order += 1;
  }
  return order;
#endif
}

#endif /* ALLO_ORDER_H */
