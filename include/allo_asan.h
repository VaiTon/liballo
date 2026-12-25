#ifndef ALLO_ASAN_H
#define ALLO_ASAN_H

// ASAN integration helpers
// GCC defines __SANITIZE_ADDRESS__ when ASan is enabled. Clang is queried with
// __has_feature, inside a block guarded by __clang__ because other compilers
// may not support that operator.
#if defined(__SANITIZE_ADDRESS__)
  #include <sanitizer/asan_interface.h>
  #define ALLOC_POISON(addr, size) ASAN_POISON_MEMORY_REGION(addr, size)
  #define ALLOC_UNPOISON(addr, size) ASAN_UNPOISON_MEMORY_REGION(addr, size)
#elif defined(__clang__)
  /* clang supports __has_feature */
  #if __has_feature(address_sanitizer)
    #include <sanitizer/asan_interface.h>
    #define ALLOC_POISON(addr, size) ASAN_POISON_MEMORY_REGION(addr, size)
    #define ALLOC_UNPOISON(addr, size) ASAN_UNPOISON_MEMORY_REGION(addr, size)
  #else
    #define ALLOC_POISON(addr, size) ((void)(addr), (void)(size))
    #define ALLOC_UNPOISON(addr, size) ((void)(addr), (void)(size))
  #endif
#else
  #define ALLOC_POISON(addr, size) ((void)(addr), (void)(size))
  #define ALLOC_UNPOISON(addr, size) ((void)(addr), (void)(size))
#endif

#endif /* ALLO_ASAN_H */
