#include <sys/mman.h>
#include <unistd.h>

/* mremap() is Linux-only. Elsewhere it is emulated with POSIX calls; define
 * ALLO_NO_MREMAP to exercise that path on Linux too. */
#if defined(__linux__) && !defined(ALLO_NO_MREMAP)
  #define ALLO_HAVE_MREMAP
#else
  #include <string.h>
#endif

#ifndef MAP_ANONYMOUS
  #define MAP_ANONYMOUS MAP_ANON
#endif

static inline void *allo_os_mmap(size_t length) {
  void *ptr = mmap(NULL, length, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (ptr == MAP_FAILED) {
    return NULL;
  }
  return ptr;
}

static inline int allo_os_munmap(void *addr, size_t length) {
  return munmap(addr, length);
}

/* Both lengths must be multiples of the page size. On failure the original
 * mapping is left untouched. */
static inline void *allo_os_mremap(void *addr, size_t old_len, size_t new_len) {
#ifdef ALLO_HAVE_MREMAP
  void *ptr = mremap(addr, old_len, new_len, MREMAP_MAYMOVE);
  if (ptr == MAP_FAILED) {
    return NULL;
  }
  return ptr;
#else
  if (new_len <= old_len) {
    // Shrink in place by unmapping the tail.
    if (new_len < old_len &&
        munmap((char *)addr + new_len, old_len - new_len) != 0) {
      return NULL;
    }
    return addr;
  }
  void *ptr = allo_os_mmap(new_len);
  if (ptr) {
    memcpy(ptr, addr, old_len);
    munmap(addr, old_len);
  }
  return ptr;
#endif
}

static inline size_t allo_os_get_page_size(void) {
  return (size_t)sysconf(_SC_PAGESIZE);
}
