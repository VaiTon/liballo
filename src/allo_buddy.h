#ifndef ALLO_BUDDY_H
#define ALLO_BUDDY_H

#include "allo.h"

/* Internal: true when nothing is allocated from the buddy allocator `a`. */
bool allo_buddy_is_empty(allo_t *a);

#endif /* ALLO_BUDDY_H */
