#include "allo.h"
#include "allo_assert.h"
#include "allo_buddy.h"
#include "allo_mem.h"
#include <stdint.h>

#define POOL_COUNT 8
// The buddy tier starts with one 16 MiB region and adds a region twice as large
// as the previous one whenever all are full: 8 regions, about 4 GiB in total.
#define BUDDY_FIRST_SIZE (16UL * 1024UL * 1024UL)
#define BUDDY_MAX_REGIONS 8
#define SMALL_OBJ_LIMIT 2048UL
#define MEDIUM_OBJ_LIMIT (1024UL * 1024UL)

static const size_t pool_sizes[POOL_COUNT] = {16,  32,  64,   128,
                                              256, 512, 1024, 2048};
static const size_t pool_blocks[POOL_COUNT] = {4096, 2048, 1024, 512,
                                               256,  128,  64,   32};

typedef struct {
  allo_t page;
  allo_t buddies[BUDDY_MAX_REGIONS];
  size_t buddy_count;
  allo_t pools[POOL_COUNT];
} gen_state_t;

typedef struct {
  gen_state_t *state;
} gen_context_t;

static const uint8_t pool_index_table[128] = {
    0,                                              // 1..16 bytes
    1,                                              // 17..32 bytes
    2, 2,                                           // 33..64 bytes
    3, 3, 3, 3,                                     // 65..128 bytes
    4, 4, 4, 4, 4, 4, 4, 4,                         // 129..256 bytes
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, // 257..512 bytes

    // 513..1024 bytes
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6,
    6, 6, 6, 6, 6, 6, 6,

    // 1025..2048 bytes
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7};

static inline int get_pool_index(size_t size) {
  if (size == 0)
    return 0;

  size_t idx = (size - 1) >> 4;

  if (idx > 127)
    return 7;

  return pool_index_table[idx];
}

static bool gen_is_buddy(const gen_state_t *s, const allo_t *a) {
  for (size_t i = 0; i < s->buddy_count; i++) {
    if (a == &s->buddies[i])
      return true;
  }
  return false;
}

static allo_error_t gen_add_buddy(gen_state_t *s) {
  if (s->buddy_count == BUDDY_MAX_REGIONS)
    return ALLO_ERR_NOMEM;
  allo_error_t err =
      make_buddy_allocator(&s->buddies[s->buddy_count], &s->page, NULL,
                           BUDDY_FIRST_SIZE << s->buddy_count);
  if (err == ALLO_OK)
    s->buddy_count++;
  return err;
}

/* Allocates from the buddy tier, growing it when every region is full. */
static void *gen_buddy_alloc(gen_state_t *s, size_t size) {
  for (size_t i = 0; i < s->buddy_count; i++) {
    void *ptr = allo_alloc(&s->buddies[i], size);
    if (ptr)
      return ptr;
  }
  if (gen_add_buddy(s) != ALLO_OK)
    return NULL;
  return allo_alloc(&s->buddies[s->buddy_count - 1], size);
}

/*
 * Returns empty regions to the OS. The last region is destroyed only while the
 * one before it is empty too, so one spare remains and a program oscillating
 * around a region boundary does not map and unmap on every call. The first
 * region holds the pools and is never released.
 */
static void gen_release_empty_regions(gen_state_t *s) {
  while (s->buddy_count > 1 &&
         allo_buddy_is_empty(&s->buddies[s->buddy_count - 1]) &&
         allo_buddy_is_empty(&s->buddies[s->buddy_count - 2])) {
    allo_destroy(&s->buddies[--s->buddy_count]);
  }
}

/* Frees a block from the tier that owns it. */
static void gen_release_block(gen_state_t *s, allo_t *owner, void *ptr,
                              size_t size) {
  bool in_buddy = gen_is_buddy(s, owner);
  allo_free(owner, ptr, size);
  if (in_buddy)
    gen_release_empty_regions(s);
}

/*
 * Returns the tier that owns `ptr`, or NULL when the pointer was not allocated
 * by this allocator. `size` is only a hint used to probe the expected pool
 * first: ownership is always decided by containment so that requests which
 * spilled to a larger tier are routed back to the allocator that really served
 * them.
 */
static allo_t *gen_owner(gen_state_t *s, const void *ptr, size_t size) {
  if (size > 0 && size <= SMALL_OBJ_LIMIT) {
    int idx = get_pool_index(size);
    if (allo_contains(&s->pools[idx], ptr) == ALLO_CONTAINS_YES)
      return &s->pools[idx];
  }
  for (int i = 0; i < POOL_COUNT; i++) {
    if (allo_contains(&s->pools[i], ptr) == ALLO_CONTAINS_YES)
      return &s->pools[i];
  }
  // Pool buffers are carved out of the first buddy region, so pools must be
  // checked before the buddy regions.
  for (size_t i = 0; i < s->buddy_count; i++) {
    if (allo_contains(&s->buddies[i], ptr) == ALLO_CONTAINS_YES)
      return &s->buddies[i];
  }
  if (allo_contains(&s->page, ptr) == ALLO_CONTAINS_YES)
    return &s->page;
  return NULL;
}

static void gen_free_fn(allo_t *self, void *ptr, size_t size);

static void *gen_alloc_fn(allo_t *self, size_t size) {
  if (size == 0)
    return NULL;
  gen_context_t *ctx = (gen_context_t *)self->_state;
  gen_state_t *s = ctx->state;

  if (size <= SMALL_OBJ_LIMIT) {
    int idx = get_pool_index(size);
    void *ptr = allo_alloc(&s->pools[idx], size);
    if (ptr)
      return ptr;
    // The pool for this size class is exhausted: spill to the buddy tier and
    // finally to the OS. This keeps a general-purpose allocator usable even
    // when one size class is over-subscribed.
    ptr = gen_buddy_alloc(s, size);
    if (ptr)
      return ptr;
    return allo_alloc(&s->page, size);
  }
  if (size <= MEDIUM_OBJ_LIMIT) {
    void *ptr = gen_buddy_alloc(s, size);
    if (ptr)
      return ptr;
    return allo_alloc(&s->page, size);
  }
  return allo_alloc(&s->page, size);
}

static void *gen_realloc_fn(allo_t *self, void *ptr, size_t old_size,
                            size_t new_size) {
  if (!ptr)
    return gen_alloc_fn(self, new_size);
  if (new_size == 0) {
    gen_free_fn(self, ptr, old_size);
    return NULL;
  }

  gen_context_t *ctx = (gen_context_t *)self->_state;
  gen_state_t *s = ctx->state;
  allo_t *owner = gen_owner(s, ptr, old_size);
  if (!owner) {
    ALLO_ASSERT(owner != NULL && "Pointer not owned by this allocator");
    return NULL;
  }

  // Resize in place when the destination is the tier that already owns the
  // block. Otherwise fall through to a cross-tier move.
  if (new_size <= SMALL_OBJ_LIMIT) {
    int idx = get_pool_index(new_size);
    if (owner == &s->pools[idx])
      return allo_realloc(owner, ptr, old_size, new_size);
  } else if (new_size <= MEDIUM_OBJ_LIMIT) {
    if (gen_is_buddy(s, owner)) {
      void *resized = allo_realloc(owner, ptr, old_size, new_size);
      if (resized)
        return resized;
    }
  } else if (owner == &s->page) {
    return allo_realloc(owner, ptr, old_size, new_size);
  }

  // Move to the preferred tier for the new size.
  void *new_ptr = gen_alloc_fn(self, new_size);
  if (new_ptr) {
    size_t copy_size = old_size < new_size ? old_size : new_size;
    allo_memcpy(new_ptr, ptr, copy_size);
    gen_release_block(s, owner, ptr, old_size);
    return new_ptr;
  }

  // Preferred tier is full: retry with the owner, which may still be able to
  // resize in place (e.g. a pool block or a buddy block of the same order).
  return allo_realloc(owner, ptr, old_size, new_size);
}

static void gen_free_fn(allo_t *self, void *ptr, size_t size) {
  if (!ptr)
    return;
  gen_context_t *ctx = (gen_context_t *)self->_state;
  gen_state_t *s = ctx->state;

  allo_t *owner = gen_owner(s, ptr, size);
  if (!owner) {
    ALLO_ASSERT(owner != NULL && "Pointer not owned by this allocator");
    return;
  }
  gen_release_block(s, owner, ptr, size);
}

static void gen_destroy_fn(allo_t *self) {
  gen_context_t *ctx = (gen_context_t *)self->_state;
  gen_state_t *s = ctx->state;

  // Tear down pools before the buddy regions (they return their buffers to
  // them) and the regions before page (they return buffers and metadata to it). None of these
  // allocators destroy their child, so ordering is explicit here.
  for (int i = 0; i < POOL_COUNT; i++) {
    allo_destroy(&s->pools[i]);
  }
  for (size_t i = 0; i < s->buddy_count; i++) {
    allo_destroy(&s->buddies[i]);
  }

  // `s` itself lives in a page owned by this allocator; destroying the page
  // allocator reclaims it together with every other mapping.
  allo_t page = s->page;
  allo_destroy(&page);
}

static allo_contains_t gen_contains_fn(allo_t *self, const void *ptr) {
  gen_context_t *ctx = (gen_context_t *)self->_state;
  return gen_owner(ctx->state, ptr, 0) ? ALLO_CONTAINS_YES : ALLO_CONTAINS_NO;
}

allo_error_t make_gen_allocator(allo_t *out) {
  if (!out)
    return ALLO_ERR_INVAL;

  // Use page allocator to bootstrap the internal state
  allo_t page;
  allo_error_t err = make_page_allocator(&page);
  if (err != ALLO_OK) {
    return err;
  }

  gen_state_t *s = allo_alloc(&page, sizeof(gen_state_t));
  if (!s) {
    allo_destroy(&page);
    return ALLO_ERR_NOMEM;
  }

  s->page = page;

  s->buddy_count = 0;
  err = gen_add_buddy(s);
  if (err != ALLO_OK) {
    page = s->page;
    allo_free(&page, s, sizeof(gen_state_t));
    allo_destroy(&page);
    return err;
  }

  // Create pools backed by the first buddy region
  for (int i = 0; i < POOL_COUNT; i++) {
    err = make_pool_allocator(&s->pools[i], &s->buddies[0], NULL, pool_sizes[i],
                              pool_blocks[i]);
    if (err != ALLO_OK) {
      // Cleanup already created pools
      for (int j = 0; j < i; j++)
        allo_destroy(&s->pools[j]);
      allo_destroy(&s->buddies[0]);
      page = s->page;
      allo_free(&page, s, sizeof(gen_state_t));
      allo_destroy(&page);
      return err;
    }
  }

  *out = (allo_t){._alloc = gen_alloc_fn,
                  ._realloc = gen_realloc_fn,
                  ._free_mem = gen_free_fn,
                  ._destroy = gen_destroy_fn,
                  ._contains = gen_contains_fn};

  gen_context_t *ctx = (gen_context_t *)out->_state;
  ctx->state = s;

  return ALLO_OK;
}
