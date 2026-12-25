#ifndef ALLO_H
#define ALLO_H

#include <stdbool.h>
#include <stddef.h>

#define ALLO_MAX_ALLOCATOR_CTX_SIZE 128

typedef enum {
  ALLO_OK = 0,
  ALLO_ERR_NOMEM = -1,
  ALLO_ERR_INVAL = -2,
} allo_error_t;

/**
 * The main allocator structure.
 *
 * You MUST NOT create, destroy, or manipulate this structure directly.
 * Instead, use the provided factory functions (e.g., `make_c_allocator`,
 * `make_arena_allocator`) to create instances of allocators, and use the
 * `allo_alloc`, `allo_free`, and `allo_destroy` functions to manage memory and
 * the allocator's lifecycle.
 *
 * The struct is not exposed as an opaque type to allow for stack allocation and
 * embedding in other structures, but its internal state should be considered
 * private and not accessed directly. Always use the provided functions to
 * interact with the allocator.
 *
 */
typedef enum {
  ALLO_CONTAINS_NO = 0,
  ALLO_CONTAINS_YES = 1,
  ALLO_CONTAINS_UNKNOWN = 2,
} allo_contains_t;

typedef struct allo {
  void *(*_alloc)(struct allo *self, size_t size);
  void *(*_realloc)(struct allo *self, void *ptr, size_t old_size,
                    size_t new_size);
  void (*_free_mem)(struct allo *self, void *ptr, size_t size);
  void (*_destroy)(struct allo *self);
  allo_contains_t (*_contains)(struct allo *self, const void *ptr);
  _Alignas(max_align_t) char _state[ALLO_MAX_ALLOCATOR_CTX_SIZE];
} allo_t;

/*
 * The most fundamental allocator, directly requesting pages from the OS.
 *
 * Each allocation is rounded up to the nearest page size and is page-aligned.
 * Extremely slow due to system calls, but useful as a backing for other
 * allocators.
 */
allo_error_t make_page_allocator(allo_t *out);

/*
 * A simple linear allocator that uses a fixed-size external buffer.
 *
 * It cannot free individual allocations; memory is reclaimed when the buffer is
 * reset or destroyed.
 *
 * `buffer` must be aligned to `_Alignof(max_align_t)`. Use `ALLO_ALIGNED_BUF`
 * to create a suitable buffer. Consider allocating on the heap with a page
 * allocator if you need a large buffer, as stack space is often limited.
 */
allo_error_t make_fixed_buf_allocator(allo_t *out, void *buffer, size_t size);

/*
 * A growable region-based allocator that allocates memory in large blocks.
 *
 * Like the buffer allocator, it does not support individual frees, but it can
 * grow indefinitely.
 *
 * It uses the provided child allocator to manage its blocks.
 */
allo_error_t make_arena_allocator(allo_t *out, allo_t *child,
                                  size_t block_size);

/*
 * Efficiently manages a set of fixed-size blocks.
 *
 * Supports individual frees by returning blocks to a free list. Ideal for
 * frequent allocations of objects of the same size.
 *
 * If buffer is NULL, it uses the child allocator to allocate the pool buffer.
 * A caller-supplied buffer must be aligned to `_Alignof(max_align_t)`, hold at
 * least `block_size * total_blocks` bytes, and `block_size` must be a multiple
 * of `_Alignof(max_align_t)`; otherwise ALLO_ERR_INVAL is returned.
 */
allo_error_t make_pool_allocator(allo_t *out, allo_t *child, void *buffer,
                                 size_t block_size, size_t total_blocks);

/*
 * A binary buddy allocator that manages a fixed-size buffer.
 *
 * It allocates memory in powers of two, splitting larger blocks into "buddies"
 * and merging them back together when freed. This significantly reduces
 * external fragmentation compared to simple free lists.
 *
 * If buffer is NULL, the buddy region itself is allocated from `child`. Even
 * with a caller-supplied buffer, `child` is required for the allocator's
 * internal metadata (free lists and bitmap). A caller-supplied buffer must be
 * aligned to `_Alignof(max_align_t)` and its size must be a power of two.
 */
allo_error_t make_buddy_allocator(allo_t *out, allo_t *child, void *buffer,
                                  size_t size);

/*
 * A fallback allocator that tries a primary allocator first, then a secondary.
 * The primary allocator must provide definitive containment results (its
 * `_contains` callback must never return ALLO_CONTAINS_UNKNOWN). This is
 * required to route frees and reallocations without passing a fallback-owned
 * pointer to the primary allocator.
 */
allo_error_t make_fallback_allocator(allo_t *out, allo_t *primary,
                                     allo_t *fallback);

#ifndef ALLO_FREESTANDING
/*
 * A thread-safe wrapper that adds a mutex around an existing allocator.
 *
 * It uses C11 `mtx_t` to ensure that only one thread can access the target
 * allocator at a time.
 */
allo_error_t make_mtx_allocator(allo_t *out, allo_t *target);

/*
 * Wraps the standard C library malloc/free functions.
 */
allo_error_t make_c_allocator(allo_t *out);

/*
 * A high-performance, general-purpose allocator.
 *
 * It uses a multi-tiered strategy:
 * - Small objects (<= 2 KiB) are handled by specialized pool allocators.
 * - Medium objects (2 KiB - 1 MiB) are handled by a buddy allocator, which
 *   adds larger regions as the existing ones fill up.
 * - Large objects (> 1 MiB) are handled directly by the page allocator.
 *
 * When a tier is exhausted, requests spill to the next tier and finally to the
 * page allocator, so capacity is limited by the OS rather than by the fixed
 * size of the internal pools and buddy region.
 */
allo_error_t make_gen_allocator(allo_t *out);
#endif

/**
 * Allocates memory using the provided allocator. Successful allocations are
 * aligned to `_Alignof(max_align_t)`. If allocation fails, it returns NULL.
 */
static inline void *allo_alloc(allo_t *a, size_t size) {
  return a->_alloc(a, size);
}

/**
 * Frees memory allocated by the allocator. The `size` parameter must match the
 * size used during allocation. Passing an incorrect size is Undefined Behavior.
 */
static inline void allo_free(allo_t *a, void *ptr, size_t size) {
  a->_free_mem(a, ptr, size);
}

/**
 * Destroys the allocator, releasing any resources it holds. After this call,
 * using the allocator or any memory allocated by it is Undefined Behavior.
 *
 * Calling this function on an uninitialized allocator (or an allocator whose
 * initialization failed) is Undefined Behavior. Not all allocators have a
 * destroy function; in that case, this function does nothing.
 *
 * Note: Allocators that use a child allocator do NOT destroy the child
 * allocator when they are destroyed.
 */
static inline void allo_destroy(allo_t *a) {
  if (a->_destroy) {
    a->_destroy(a);
  }
}

/**
 * Returns a tristate value indicating if the allocator contains the pointer.
 *
 * - ALLO_CONTAINS_YES: Pointer definitely belongs to this allocator.
 * - ALLO_CONTAINS_NO: Pointer definitely does NOT belong to this allocator.
 * - ALLO_CONTAINS_UNKNOWN: Allocator does not track this information (e.g.
 * Libc).
 */
static inline allo_contains_t allo_contains(allo_t *a, const void *ptr) {
  if (a->_contains) {
    return a->_contains(a, ptr);
  }
  return ALLO_CONTAINS_UNKNOWN;
}

/**
 * Allocates memory for an array of `n` elements of `size` bytes each, and
 * initializes all bytes to zero. If the allocation fails, it returns NULL.
 */
void *allo_calloc(allo_t *a, size_t n, size_t size);

/**
 * Reallocates memory previously allocated by the allocator.
 *
 * The `old_size` must match the size used during the original allocation,
 * otherwise the behavior is undefined.
 *
 * If the reallocation fails, it returns NULL, and the original memory block
 * remains unchanged.
 */
void *allo_realloc(allo_t *a, void *ptr, size_t old_size, size_t new_size);

/**
 * Convenience macro to round up a size to the nearest multiple of an alignment.
 * This must be used with the fixed buffer allocator.
 */

#define ALLO_ALIGNED_BUF(name, size) _Alignas(max_align_t) char(name)[(size)]

#define ALLO_IS_ALIGNED(ptr, align)                                            \
  ((align) != 0 && (((size_t)(ptr) & ((size_t)(align) - 1)) == 0))

#endif /* ALLO_H */
