#include "allo.h"
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// We need a reasonable upper bound to avoid enormous stack allocations in the
// harness, but the *actual* limits used in each run will be determined by the
// input.
#define ABSOLUTE_MAX_POINTERS 128
#define ABSOLUTE_MAX_ALLOC (2 * 1024 * 1024)
// Large blocks, outside the tracked set, that make the gen allocator add and
// release buddy regions.
#define BALLAST_COUNT 64
#define BALLAST_SIZE ((size_t)1024 * 1024)
// Blocks used to exhaust one gen size class, so that later requests spill.
#define DRAIN_MAX 4096

typedef enum {
  OP_ALLOC = 0,
  OP_FREE = 1,
  OP_REALLOC = 2,
  OP_COUNT
} operation_t;

typedef struct {
  void *ptr;
  size_t size;
  uint8_t magic; // For data integrity verification
} tracker_t;

static size_t fuzz_size(uint16_t raw, size_t maximum, uint8_t selector) {
  if (selector == 2 && raw == UINT16_MAX)
    return SIZE_MAX - 7;
  if (raw == UINT16_MAX - 1)
    return maximum;
  if (raw == UINT16_MAX - 2 && maximum >= 2048)
    return 2048;
  if (raw == UINT16_MAX - 3 && maximum >= 1024 * 1024)
    return 1024 * 1024;
  return raw % maximum;
}


// Alignment and ownership guarantees that every live pointer must satisfy.
static void check_pointer(allo_t *a, const void *ptr) {
  if (!ptr)
    return;
  if ((uintptr_t)ptr % _Alignof(max_align_t) != 0)
    abort();
  if (allo_contains(a, ptr) == ALLO_CONTAINS_NO)
    abort();
}

static void toggle_ballast(allo_t *a, unsigned char **ballast, size_t slot) {
  unsigned char mark = (unsigned char)(slot + 1);
  if (ballast[slot]) {
    if (ballast[slot][0] != mark || ballast[slot][BALLAST_SIZE - 1] != mark)
      abort();
    allo_free(a, ballast[slot], BALLAST_SIZE);
    ballast[slot] = NULL;
    return;
  }
  ballast[slot] = allo_alloc(a, BALLAST_SIZE);
  if (ballast[slot]) {
    check_pointer(a, ballast[slot]);
    ballast[slot][0] = mark;
    ballast[slot][BALLAST_SIZE - 1] = mark;
  }
}

int LLVMFuzzerTestOneInput(const uint8_t *Data, size_t Size) {
  // Need at least enough bytes for global config (selector + max_ptrs +
  // max_alloc)
  if (Size < 7)
    return 0;

  // --- 1. Global Configuration via Input ---
  uint8_t selector = Data[0] % 10;

  // Determine how many pointers we will track in this run (1 to
  // ABSOLUTE_MAX_POINTERS)
  size_t active_max_pointers = (Data[1] % ABSOLUTE_MAX_POINTERS) + 1;

  // Determine the maximum allocation size for this run (1 to
  // ABSOLUTE_MAX_ALLOC)
  size_t active_max_alloc =
      ((Data[2] << 16) | (Data[3] << 8) | Data[4]) % ABSOLUTE_MAX_ALLOC + 1;

  size_t offset = 5;

  allo_t a;
  allo_t child;
  allo_t secondary; // fallback target, or the allocator wrapped by the mutex
  void *backing_buffer = NULL;
  int is_complex = 0;
  int is_gen = 0;
  unsigned char *ballast[BALLAST_COUNT] = {0};
  static void *drained[DRAIN_MAX];
  size_t drained_count = 0;
  size_t drained_size = 0;

  // --- 2. Allocator Instantiation via Input ---
  switch (selector) {
  case 0: // C Allocator
    if (make_c_allocator(&a) != ALLO_OK)
      return 0;
    break;
  case 1: // Page Allocator
    if (make_page_allocator(&a) != ALLO_OK)
      return 0;
    break;
  case 2: // Fixed Buffer Allocator
  {
    if (offset + 2 > Size)
      return 0;
    // Buffer size between 1 and active_max_alloc * active_max_pointers
    size_t buf_size = ((Data[offset] << 8) | Data[offset + 1]) %
                          (active_max_alloc * active_max_pointers + 1) +
                      1;
    offset += 2;
    backing_buffer = malloc(buf_size);
    if (make_fixed_buf_allocator(&a, backing_buffer, buf_size) != ALLO_OK) {
      free(backing_buffer);
      return 0;
    }
    is_complex = 1;
    break;
  }
  case 3: // Arena Allocator
  {
    if (offset + 2 > Size)
      return 0;
    // Block size between 1 and 65536
    size_t block_size = ((Data[offset] << 8) | Data[offset + 1]) + 1;
    offset += 2;
    if (make_c_allocator(&child) != ALLO_OK)
      return 0;
    if (make_arena_allocator(&a, &child, block_size) != ALLO_OK)
      return 0;
    is_complex = 2;
    break;
  }
  case 4: // Pool Allocator
  {
    if (offset + 4 > Size)
      return 0;
    // Block size between 1 and 4096
    size_t pool_block_size =
        ((Data[offset] << 8) | Data[offset + 1]) % 4096 + 1;
    offset += 2;
    // Total blocks between 1 and 1024
    size_t total_blocks = ((Data[offset] << 8) | Data[offset + 1]) % 1024 + 1;
    offset += 2;
    if (make_c_allocator(&child) != ALLO_OK)
      return 0;
    if (make_pool_allocator(&a, &child, NULL, pool_block_size, total_blocks) !=
        ALLO_OK)
      return 0;
    is_complex = 3;
    break;
  }
  case 5: // Buddy Allocator
  {
    if (offset + 1 > Size)
      return 0;
    // Size between 1024 and 1048576 (power of 2)
    size_t buddy_size = 1ULL << ((Data[offset++] % 11) + 10);
    if (make_c_allocator(&child) != ALLO_OK)
      return 0;
    if (make_buddy_allocator(&a, &child, NULL, buddy_size) != ALLO_OK)
      return 0;
    is_complex = 4;
    break;
  }
  case 6: // Gen Allocator
    if (make_gen_allocator(&a) != ALLO_OK)
      return 0;
    is_gen = 1;
    break;
  case 7: // Pool Allocator over a caller buffer of exactly the needed size
  {
    if (offset + 2 > Size)
      return 0;
    size_t align = _Alignof(max_align_t);
    size_t block_size = ((size_t)(Data[offset] % 32) + 1) * align;
    size_t total_blocks = (size_t)Data[offset + 1] + 1;
    offset += 2;
    backing_buffer = malloc(block_size * total_blocks);
    // A size that would need rounding must be refused.
    if (make_pool_allocator(&a, NULL, backing_buffer, block_size - 1,
                            total_blocks) != ALLO_ERR_INVAL)
      abort();
    if (make_pool_allocator(&a, NULL, backing_buffer, block_size,
                            total_blocks) != ALLO_OK)
      abort();
    is_complex = 1;
    break;
  }
  case 8: // Fallback: a small primary that fills up, then libc
  {
    if (offset + 1 > Size)
      return 0;
    int kind = Data[offset++] % 3;
    if (make_c_allocator(&secondary) != ALLO_OK)
      return 0;
    allo_error_t err;
    if (kind == 0) {
      backing_buffer = malloc(4096);
      err = make_fixed_buf_allocator(&child, backing_buffer, 4096);
    } else if (kind == 1) {
      err = make_pool_allocator(&child, &secondary, NULL, 256, 16);
    } else {
      err = make_buddy_allocator(&child, &secondary, NULL, 16384);
    }
    if (err != ALLO_OK ||
        make_fallback_allocator(&a, &child, &secondary) != ALLO_OK)
      abort();
    is_complex = 5;
    break;
  }
  case 9: // Mutex wrapper around the gen allocator
    if (make_gen_allocator(&secondary) != ALLO_OK)
      return 0;
    if (make_mtx_allocator(&a, &secondary) != ALLO_OK)
      abort();
    is_complex = 6;
    is_gen = 1;
    break;
  default:
    return 0;
  }

  // --- 3. State Setup ---
  tracker_t tracked[ABSOLUTE_MAX_POINTERS];
  memset(tracked, 0, sizeof(tracked));

  if (is_gen && offset + 2 <= Size) {
    size_t blocks = Data[offset] % (BALLAST_COUNT + 1);
    uint8_t drain = Data[offset + 1];
    offset += 2;
    for (size_t i = 0; i < blocks; i++)
      toggle_ballast(&a, ballast, i);
    if (drain & 0x80) {
      drained_size = (size_t)16 << (drain & 7);
      size_t wanted = 65536 / drained_size; // the capacity of that pool
      while (drained_count < wanted) {
        void *ptr = allo_alloc(&a, drained_size);
        if (!ptr)
          break;
        drained[drained_count++] = ptr;
      }
    }
  }

  // --- 4. Operation Loop ---
  while (offset < Size) {
    uint8_t op_byte = Data[offset++];
    operation_t op = (op_byte & 0x03) % OP_COUNT;

    if (is_gen && (op_byte & 0x03) == 3) {
      toggle_ballast(&a, ballast, (op_byte >> 2) % BALLAST_COUNT);
      continue;
    }

    // Target an index within our currently active max pointers
    uint8_t index = (op_byte >> 2) % active_max_pointers;

    if (op == OP_ALLOC) {
      if (offset + 2 > Size)
        break;
      size_t alloc_size = fuzz_size(
          (uint16_t)((Data[offset] << 8) | Data[offset + 1]), active_max_alloc,
          selector);
      offset += 2;

      // Verify integrity before overwriting
      if (tracked[index].ptr && tracked[index].size > 0) {
        uint8_t *mem = (uint8_t *)tracked[index].ptr;
        for (size_t i = 0; i < tracked[index].size; i++) {
          if (mem[i] != tracked[index].magic) {
            abort(); // Data corruption detected
          }
        }
        allo_free(&a, tracked[index].ptr, tracked[index].size);
      }

      void *new_ptr = allo_alloc(&a, alloc_size);
      check_pointer(&a, new_ptr);
      tracked[index].ptr = new_ptr;
      tracked[index].size = new_ptr ? alloc_size : 0;
      tracked[index].magic =
          op_byte; // Use op_byte as unique magic for this allocation

      if (new_ptr && alloc_size > 0) {
        memset(new_ptr, tracked[index].magic, alloc_size);
      }
    } else if (op == OP_FREE) {
      if (tracked[index].ptr) {
        // Verify integrity before freeing
        if (tracked[index].size > 0) {
          uint8_t *mem = (uint8_t *)tracked[index].ptr;
          for (size_t i = 0; i < tracked[index].size; i++) {
            if (mem[i] != tracked[index].magic) {
              abort(); // Data corruption detected
            }
          }
        }
        allo_free(&a, tracked[index].ptr, tracked[index].size);
        tracked[index].ptr = NULL;
        tracked[index].size = 0;
      }
    } else if (op == OP_REALLOC) {
      if (offset + 2 > Size)
        break;
      size_t new_size = fuzz_size(
          (uint16_t)((Data[offset] << 8) | Data[offset + 1]),
          active_max_alloc, selector);
      offset += 2;

      // Verify integrity before reallocating
      if (tracked[index].ptr && tracked[index].size > 0) {
        uint8_t *mem = (uint8_t *)tracked[index].ptr;
        for (size_t i = 0; i < tracked[index].size; i++) {
          if (mem[i] != tracked[index].magic) {
            abort(); // Data corruption detected
          }
        }
      }

      void *new_ptr =
          allo_realloc(&a, tracked[index].ptr, tracked[index].size, new_size);

      check_pointer(&a, new_ptr);
      if (new_ptr || new_size == 0) {
        size_t preserved_size =
            tracked[index].size < new_size ? tracked[index].size : new_size;
        const uint8_t *resized = (const uint8_t *)new_ptr;
        for (size_t i = 0; i < preserved_size; ++i) {
          if (resized[i] != tracked[index].magic)
            abort();
        }
        tracked[index].ptr = new_ptr;
        tracked[index].size = new_size;
        tracked[index].magic = op_byte; // Update magic for new state

        if (tracked[index].ptr && new_size > 0) {
          // Re-fill the entire new block to ensure integrity moving forward
          memset(tracked[index].ptr, tracked[index].magic, new_size);
        }
      }
    }
  }

  // --- 5. Teardown ---
  for (int i = 0; i < (int)active_max_pointers; i++) {
    if (tracked[i].ptr) {
      // Final integrity check before teardown
      if (tracked[i].size > 0) {
        uint8_t *mem = (uint8_t *)tracked[i].ptr;
        for (size_t j = 0; j < tracked[i].size; j++) {
          if (mem[j] != tracked[i].magic) {
            abort();
          }
        }
      }
      allo_free(&a, tracked[i].ptr, tracked[i].size);
    }
  }

  for (size_t i = 0; i < BALLAST_COUNT; i++) {
    if (ballast[i])
      toggle_ballast(&a, ballast, i);
  }
  for (size_t i = 0; i < drained_count; i++)
    allo_free(&a, drained[i], drained_size);

  allo_destroy(&a);
  if (is_complex == 1) {
    // The buffer must be usable again once the allocator is destroyed.
    if (selector == 7)
      memset(backing_buffer, 0, _Alignof(max_align_t));
    free(backing_buffer);
  } else if (is_complex == 5) {
    allo_destroy(&child);
    allo_destroy(&secondary);
    free(backing_buffer);
  } else if (is_complex == 6) {
    allo_destroy(&secondary);
  } else if (is_complex >= 2) {
    allo_destroy(&child);
  }

  return 0;
}

#ifndef FUZZING_DRIVER
  #include <stdio.h>
int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "Usage: %s <input_file>\n", argv[0]);
    return 1;
  }
  FILE *f = fopen(argv[1], "rb");
  if (!f) {
    perror("fopen");
    return 1;
  }
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *data = malloc(size);
  if (fread(data, 1, size, f) != (size_t)size) {
    perror("fread");
    return 1;
  }
  fclose(f);
  LLVMFuzzerTestOneInput(data, size);
  free(data);
  return 0;
}
#endif
