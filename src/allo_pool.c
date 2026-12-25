#include "allo.h"
#include "allo_asan.h"
#include "allo_assert.h"
#include "allo_mem.h"

typedef struct pool_free_node {
  struct pool_free_node *next;
} pool_free_node_t;

typedef struct {
  void *buffer;
  size_t block_size;
  size_t total_blocks;
  pool_free_node_t *free_list;
  int own_buffer;
  allo_t *child;
} pool_context_t;

static_assert(sizeof(pool_context_t) <= ALLO_MAX_ALLOCATOR_CTX_SIZE,
              "Pool allocator context exceeds maximum size");

allo_contains_t pool_contains_fn(allo_t *self, const void *ptr) {
  pool_context_t *ctx = (pool_context_t *)self->_state;
  size_t total_size;
  if (!allo_size_mul(ctx->block_size, ctx->total_blocks, &total_size)) {
    return ALLO_CONTAINS_NO;
  }
  return (ptr >= ctx->buffer && (char *)ptr < (char *)ctx->buffer + total_size)
             ? ALLO_CONTAINS_YES
             : ALLO_CONTAINS_NO;
}

void *pool_alloc_fn(allo_t *self, size_t size) {
  if (size == 0) {
    return NULL;
  }
  pool_context_t *ctx = (pool_context_t *)self->_state;
  if (size > ctx->block_size) {
    return NULL; // Requested size exceeds pool block size
  }

  if (!ctx->free_list) {
    return NULL; // Out of memory
  }

  pool_free_node_t *node = ctx->free_list;
  ALLOC_UNPOISON(node, sizeof(pool_free_node_t));
  ctx->free_list = node->next;
  ALLOC_UNPOISON(node, ctx->block_size);
  return node;
}

void *pool_realloc_fn(allo_t *self, void *ptr, size_t old_size,
                      size_t new_size) {
  ALLO_ASSERT(ptr == NULL || pool_contains_fn(self, ptr) == ALLO_CONTAINS_YES);
  pool_context_t *ctx = (pool_context_t *)self->_state;
  (void)old_size;

  if (new_size <= ctx->block_size) {
    return ptr;
  }

  return NULL;
}

void pool_free_fn(allo_t *self, void *ptr, size_t size) {
  if (!ptr)
    return;
  ALLO_ASSERT(pool_contains_fn(self, ptr) == ALLO_CONTAINS_YES);
  (void)size;
  pool_context_t *ctx = (pool_context_t *)self->_state;
  pool_free_node_t *node = (pool_free_node_t *)ptr;

  ALLOC_POISON(node, ctx->block_size);
  ALLOC_UNPOISON(node, sizeof(pool_free_node_t));

  node->next = ctx->free_list;
  ctx->free_list = node;
}

void pool_destroy_fn(allo_t *self) {
  pool_context_t *ctx = (pool_context_t *)self->_state;
  if (ctx->own_buffer) {
    allo_free(ctx->child, ctx->buffer, ctx->block_size * ctx->total_blocks);
  } else {
    // Hand the caller's buffer back in a usable state.
    ALLOC_UNPOISON(ctx->buffer, ctx->block_size * ctx->total_blocks);
  }
}

allo_error_t make_pool_allocator(allo_t *out, allo_t *child, void *buffer,
                                 size_t block_size, size_t total_blocks) {
  if (!out || (buffer == NULL && child == NULL) || block_size == 0 ||
      total_blocks == 0 ||
      (buffer && !ALLO_IS_ALIGNED(buffer, ALLO_ALIGNMENT)))
    return ALLO_ERR_INVAL;

  *out = (allo_t){._alloc = pool_alloc_fn,
                  ._realloc = pool_realloc_fn,
                  ._free_mem = pool_free_fn,
                  ._destroy = pool_destroy_fn,
                  ._contains = pool_contains_fn};

  pool_context_t *ctx = (pool_context_t *)out->_state;
  ctx->child = child;
  size_t min_size = sizeof(pool_free_node_t);
  size_t actual_block_size = block_size < min_size ? min_size : block_size;
  // Ensure each block preserves the allocator's alignment guarantee.
  if (!allo_align_up_checked(actual_block_size, ALLO_ALIGNMENT,
                             &ctx->block_size)) {
    return ALLO_ERR_INVAL;
  }
  // A caller buffer was sized for the requested block size: rounding it up
  // would make the pool run past the end of that buffer.
  if (buffer && ctx->block_size != block_size) {
    return ALLO_ERR_INVAL;
  }
  ctx->total_blocks = total_blocks;
  ctx->own_buffer = (buffer == NULL);

  size_t total_size;
  if (!allo_size_mul(ctx->block_size, total_blocks, &total_size)) {
    return ALLO_ERR_INVAL;
  }

  if (ctx->own_buffer) {
    ctx->buffer = allo_alloc(ctx->child, total_size);
    if (!ctx->buffer)
      return ALLO_ERR_NOMEM;
  } else {
    ctx->buffer = buffer;
  }

  ALLOC_POISON(ctx->buffer, total_size);

  // Initialize free list
  ctx->free_list = (pool_free_node_t *)ctx->buffer;
  pool_free_node_t *curr = ctx->free_list;
  for (size_t i = 0; i < total_blocks; ++i) {
    ALLOC_UNPOISON(curr, sizeof(pool_free_node_t));
    if (i < total_blocks - 1) {
      curr->next = (pool_free_node_t *)((char *)curr + ctx->block_size);
      curr = (pool_free_node_t *)((char *)curr + ctx->block_size);
    } else {
      curr->next = NULL;
    }
  }

  return ALLO_OK;
}
