#ifdef ALLO_FREESTANDING
  #error "Page allocator is not supported in freestanding environments"
#endif

#include "allo.h"
#include "allo_asan.h"
#include "allo_assert.h"
#include "allo_page_posix.h"

typedef struct {
  void *addr;
  size_t size;
} page_entry_t;

typedef struct {
  size_t page_size;
  page_entry_t *registry;
  size_t count;
  size_t capacity;
} page_context_t;

static_assert(sizeof(page_context_t) <= ALLO_MAX_ALLOCATOR_CTX_SIZE,
              "Page allocator context exceeds maximum size");

/* Rounds `size` up to a multiple of the OS page size, rejecting overflow. */
static bool page_round_up(size_t size, size_t page_size, size_t *out) {
  if (page_size == 0 || size > (size_t)-1 - (page_size - 1)) {
    return false;
  }
  *out = (size + page_size - 1) / page_size * page_size;
  return true;
}

static bool registry_ensure_capacity(page_context_t *ctx) {
  if (ctx->count == ctx->capacity) {
    size_t old_size = ctx->capacity * sizeof(page_entry_t);
    if (old_size > (size_t)-1 - ctx->page_size) {
      return false;
    }
    size_t new_size = old_size + ctx->page_size;
    void *new_reg = allo_os_mremap(ctx->registry, old_size, new_size);
    if (!new_reg) {
      return false;
    }
    ctx->registry = (page_entry_t *)new_reg;
    ctx->capacity = new_size / sizeof(page_entry_t);
  }
  return true;
}

static void registry_add(page_context_t *ctx, void *addr, size_t size) {
  ctx->registry[ctx->count].addr = addr;
  ctx->registry[ctx->count].size = size;
  ctx->count++;
}

static page_entry_t *registry_find(page_context_t *ctx, const void *addr) {
  for (size_t i = 0; i < ctx->count; i++) {
    if (ctx->registry[i].addr == addr) {
      return &ctx->registry[i];
    }
  }
  return NULL;
}

/* Removes `addr` and reports the mapped size recorded at allocation time. */
static bool registry_remove(page_context_t *ctx, void *addr, size_t *size_out) {
  for (size_t i = 0; i < ctx->count; i++) {
    if (ctx->registry[i].addr == addr) {
      *size_out = ctx->registry[i].size;
      // Swap with last element to keep deletion O(1)
      ctx->registry[i] = ctx->registry[ctx->count - 1];
      ctx->count--;
      return true;
    }
  }
  return false;
}

void page_free_fn(allo_t *self, void *ptr, size_t size);

void *page_alloc_fn(allo_t *self, size_t size) {
  if (size == 0) {
    return NULL;
  }
  page_context_t *ctx = (page_context_t *)self->_state;

  size_t rounded_size;
  if (!page_round_up(size, ctx->page_size, &rounded_size)) {
    return NULL;
  }

  if (!registry_ensure_capacity(ctx)) {
    return NULL;
  }

  void *ptr = allo_os_mmap(rounded_size);
  if (!ptr) {
    return NULL;
  }

  registry_add(ctx, ptr, rounded_size);

  ALLOC_POISON(ptr, rounded_size);
  ALLOC_UNPOISON(ptr, size);
  return ptr;
}

void *page_realloc_fn(allo_t *self, void *ptr, size_t old_size,
                      size_t new_size) {
  if (!ptr) {
    return page_alloc_fn(self, new_size);
  }
  if (new_size == 0) {
    page_free_fn(self, ptr, old_size);
    return NULL;
  }

  page_context_t *ctx = (page_context_t *)self->_state;
  page_entry_t *entry = registry_find(ctx, ptr);
  if (!entry) {
    return NULL;
  }

  // Trust the mapped size recorded at allocation time rather than the
  // caller-supplied `old_size`.
  size_t rounded_old = entry->size;
  size_t rounded_new;
  if (!page_round_up(new_size, ctx->page_size, &rounded_new)) {
    return NULL;
  }

  if (rounded_old == rounded_new) {
    if (new_size > old_size) {
      size_t unpoison_end = new_size < rounded_new ? new_size : rounded_new;
      if (old_size < unpoison_end) {
        ALLOC_UNPOISON((char *)ptr + old_size, unpoison_end - old_size);
      }
    } else {
      size_t poison_end = old_size < rounded_old ? old_size : rounded_old;
      if (new_size < poison_end) {
        ALLOC_POISON((char *)ptr + new_size, poison_end - new_size);
      }
    }
    return ptr;
  }

  // Unpoison everything before realloc to avoid issues with mremap
  ALLOC_UNPOISON(ptr, rounded_old);
  void *new_ptr = allo_os_mremap(ptr, rounded_old, rounded_new);

  if (!new_ptr) {
    // Restore poisoning on failure: [0, old_size) stays addressable.
    if (old_size < rounded_old) {
      ALLOC_POISON((char *)ptr + old_size, rounded_old - old_size);
    }
    return NULL;
  }

  entry->addr = new_ptr;
  entry->size = rounded_new;

  ALLOC_POISON(new_ptr, rounded_new);
  ALLOC_UNPOISON(new_ptr, new_size);
  return new_ptr;
}

void page_free_fn(allo_t *self, void *ptr, size_t size) {
  (void)size;
  if (ptr == NULL) {
    return;
  }
  page_context_t *ctx = (page_context_t *)self->_state;

  // Use the size recorded at allocation time, so the mapping is released even
  // if the caller passes a stale/wrong size. Unknown pointers are ignored
  // instead of being handed to munmap.
  size_t mapped_size;
  if (!registry_remove(ctx, ptr, &mapped_size)) {
    return;
  }

  ALLOC_UNPOISON(ptr, mapped_size);
  allo_os_munmap(ptr, mapped_size);
}

void page_destroy_fn(allo_t *self) {
  page_context_t *ctx = (page_context_t *)self->_state;
  // Reclaim all leaked pages
  for (size_t i = 0; i < ctx->count; i++) {
    allo_os_munmap(ctx->registry[i].addr, ctx->registry[i].size);
  }
  // Free the registry itself
  allo_os_munmap(ctx->registry, ctx->capacity * sizeof(page_entry_t));
}

allo_contains_t page_contains_fn(allo_t *self, const void *ptr) {
  page_context_t *ctx = (page_context_t *)self->_state;
  for (size_t i = 0; i < ctx->count; i++) {
    if (ptr >= ctx->registry[i].addr &&
        (char *)ptr < (char *)ctx->registry[i].addr + ctx->registry[i].size) {
      return ALLO_CONTAINS_YES;
    }
  }
  return ALLO_CONTAINS_NO;
}

allo_error_t make_page_allocator(allo_t *out) {
  if (!out)
    return ALLO_ERR_INVAL;

  *out = (allo_t){._alloc = page_alloc_fn,
                  ._realloc = page_realloc_fn,
                  ._free_mem = page_free_fn,
                  ._destroy = page_destroy_fn,
                  ._contains = page_contains_fn};

  page_context_t *ctx = (page_context_t *)out->_state;
  ctx->page_size = allo_os_get_page_size();
  ctx->count = 0;
  ctx->capacity = ctx->page_size / sizeof(page_entry_t);
  ctx->registry = (page_entry_t *)allo_os_mmap(ctx->page_size);

  if (!ctx->registry) {
    return ALLO_ERR_NOMEM;
  }

  return ALLO_OK;
}
