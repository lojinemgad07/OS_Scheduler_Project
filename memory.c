#include "memory.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

static FILE *memory_log;

int memoryInit(MemoryManager *memory)
{
    if (memory == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    MemoryHole *initial = malloc(sizeof(*initial));
    MemoryBuddyBlock *initial_buddy = malloc(sizeof(*initial_buddy));
    if (initial == NULL || initial_buddy == NULL)
    {
        free(initial);
        free(initial_buddy);
        return -1;
    }

    initial->start = 0;
    initial->size = MEMORY_SIZE;
    initial->next = NULL;
    memory->holes = initial;
    memory->next_fit_start = 0;
    for (int order = 0; order <= MEMORY_BUDDY_MAX_ORDER; ++order)
    {
        memory->buddy_free[order] = NULL;
    }
    initial_buddy->start = 0;
    initial_buddy->next = NULL;
    memory->buddy_free[MEMORY_BUDDY_MAX_ORDER] = initial_buddy;
    memory->internal_fragmentation = 0;
    memory->bonus_mode = MEMORY_BONUS_NONE;
    return 0;
}

void memoryDestroy(MemoryManager *memory)
{
    if (memory == NULL)
    {
        return;
    }

    MemoryHole *hole = memory->holes;
    while (hole != NULL)
    {
        MemoryHole *next = hole->next;
        free(hole);
        hole = next;
    }
    memory->holes = NULL;
    for (int order = 0; order <= MEMORY_BUDDY_MAX_ORDER; ++order)
    {
        MemoryBuddyBlock *block = memory->buddy_free[order];
        while (block != NULL)
        {
            MemoryBuddyBlock *next = block->next;
            free(block);
            block = next;
        }
        memory->buddy_free[order] = NULL;
    }
    memory->next_fit_start = 0;
    memory->internal_fragmentation = 0;
    memory->bonus_mode = MEMORY_BONUS_NONE;
}

/*
 * Take requested_size bytes from the LOW end of `hole`.
 * The unused rest of the hole stays in the list; a hole that becomes empty is
 * unlinked and freed. Shared by Worst Fit and Next Fit.
 */
static void carveFromHole(MemoryManager *memory, MemoryHole *hole,
                          int requested_size, int *start, int *allocated_size)
{
    *start = hole->start;
    *allocated_size = requested_size;
    hole->start += requested_size;
    hole->size -= requested_size;

    if (hole->size == 0)
    {
        MemoryHole **link = &memory->holes;
        while (*link != hole)
        {
            link = &(*link)->next;
        }
        *link = hole->next;
        free(hole);
    }
}

static int allocateWorstFit(MemoryManager *memory, int requested_size,
                            int *start, int *allocated_size)
{
    MemoryHole *best = NULL;
    for (MemoryHole *hole = memory->holes; hole != NULL; hole = hole->next)
    {
        if (hole->size >= requested_size &&
            (best == NULL || hole->size > best->size))
        {
            /* The list is address-sorted, so equal-sized ties keep the low address. */
            best = hole;
        }
    }

    if (best == NULL)
    {
        return 1;
    }

    carveFromHole(memory, best, requested_size, start, allocated_size);
    return 0;
}

/*
 * Next Fit.
 * The search starts at memory->next_fit_start (the address right after the last
 * successful allocation, 0 at the beginning). Because the hole list is sorted by
 * address:
 *   - the first fitting hole with start >= next_fit_start is examined before
 *     the wrap-around, so it wins immediately;
 *   - a hole that starts BEFORE next_fit_start is only examined after the
 *     wrap-around (with its full size), so we just remember the first one that fits.
 * Only a successful allocation moves the cursor; failures and frees never do.
 */
static int allocateNextFit(MemoryManager *memory, int requested_size,
                           int *start, int *allocated_size)
{
    int search_start = memory->next_fit_start;
    MemoryHole *chosen = NULL;
    MemoryHole *after_wrap = NULL;

    for (MemoryHole *hole = memory->holes; hole != NULL; hole = hole->next)
    {
        if (hole->size < requested_size)
        {
            continue;
        }
        if (hole->start >= search_start)
        {
            chosen = hole;
            break;
        }
        if (after_wrap == NULL)
        {
            after_wrap = hole;
        }
    }

    if (chosen == NULL)
    {
        chosen = after_wrap;
    }
    if (chosen == NULL)
    {
        return 1;
    }

    carveFromHole(memory, chosen, requested_size, start, allocated_size);

    int next = *start + *allocated_size;
    memory->next_fit_start = (next >= MEMORY_SIZE) ? 0 : next;
    return 0;
}

// BUDDYYY
static int GetBuddyorder(int requested_size)
{
    int size = 1;
    int order = 0;

    while (size < requested_size)
    {
        size *= 2;
        order++;
    }

    return order;
}

static int InsertBuddy(MemoryManager *memory, int order, int start)
{
    MemoryBuddyBlock *node = malloc(sizeof(*node));

    if (node == NULL)
        return -1;

    node->start = start;

    MemoryBuddyBlock *current = memory->buddy_free[order];
    MemoryBuddyBlock *previous = NULL;

    // Find the correct insertion position
    while (current != NULL && current->start < start)
    {
        previous = current;
        current = current->next;
    }

    node->next = current;

    if (previous == NULL)
        memory->buddy_free[order] = node;
    else
        previous->next = node;

    return 0;
}

static int allocateBuddy(MemoryManager *memory, int requested_size, int *start, int *allocated_size)
{
    int order = GetBuddyorder(requested_size);
    int currentOrder = order;

    // Search for a suitable free block
    while (currentOrder <= MEMORY_BUDDY_MAX_ORDER &&
           memory->buddy_free[currentOrder] == NULL)
    {
        currentOrder++;
    }

    // No suitable block exists
    if (currentOrder > MEMORY_BUDDY_MAX_ORDER)
        return 1;

    int foundOrder = currentOrder;

    // Remove the first block from the selected list
    MemoryBuddyBlock *block = memory->buddy_free[currentOrder];

    memory->buddy_free[currentOrder] = block->next;

    int blockStart = block->start;

    // Calculate the selected block size
    int size = 1;

    for (int i = 0; i < currentOrder; i++)
        size *= 2;

    // Split until we reach the required size
    while (currentOrder > order)
    {
        size /= 2;
        currentOrder--;

        if (InsertBuddy(memory, currentOrder,
                        blockStart + size) == -1)
        {
            // Undo completed splits if malloc fails
            for (int j = currentOrder + 1; j < foundOrder; j++)
            {
                free(memory->buddy_free[j]);
                memory->buddy_free[j] = NULL;
            }

            // Restore the original block
            memory->buddy_free[foundOrder] = block;

            return -1;
        }
    }

    free(block);

    *start = blockStart;
    *allocated_size = size;

    return 0;
}

// lw for merging

static int RemoveBuddy(MemoryManager *memory, int order, int start)
{
    MemoryBuddyBlock *current = memory->buddy_free[order];
    MemoryBuddyBlock *previous = NULL;

    while (current != NULL && current->start < start)
    {
        previous = current;
        current = current->next;
    }

    // Buddy not found
    if (current == NULL || current->start != start)
        return 0;

    // Remove the node
    if (previous == NULL)
        memory->buddy_free[order] = current->next;
    else
        previous->next = current->next;

    free(current);

    return 1;
}

static int freeBuddy(MemoryManager *memory, int start, int allocated_size)
{
    int size = allocated_size;
    int order = GetBuddyorder(size);
    int originalOrder = order;

    int buddies[MEMORY_BUDDY_MAX_ORDER];

    // Find all possible buddies
    while (order < MEMORY_BUDDY_MAX_ORDER)
    {
        int buddyStart = start ^ size;

        MemoryBuddyBlock *current = memory->buddy_free[order];

        while (current != NULL && current->start < buddyStart)
        {
            current = current->next;
        }

        // Buddy not found, stop merging
        if (current == NULL || current->start != buddyStart)
            break;

        // Remember the buddy to be removed
        buddies[order] = buddyStart;

        // Keep the smaller starting address
        if (buddyStart < start)
            start = buddyStart;

        size *= 2;
        order++;
    }

    // Insert the final merged block
    if (InsertBuddy(memory, order, start) == -1)
        return -1;

    // Remove the old buddy blocks
    for (int i = originalOrder; i < order; i++)
    {
        RemoveBuddy(memory, i, buddies[i]);
    }

    return 0;
}

int memoryAllocate(MemoryManager *memory, MemoryPolicy policy,
                   int requested_size, int *start, int *allocated_size)
{
    if (memory == NULL || start == NULL || allocated_size == NULL ||
        requested_size < 1 || requested_size > MEMORY_MAX_REQUEST)
    {
        errno = EINVAL;
        return -1;
    }

    switch (policy)
    {
    case MEMORY_POLICY_WORST_FIT:
        return allocateWorstFit(memory, requested_size, start, allocated_size);
    case MEMORY_POLICY_NEXT_FIT:
        return allocateNextFit(memory, requested_size, start, allocated_size);
    case MEMORY_POLICY_BUDDY:
        return allocateBuddy(memory, requested_size, start, allocated_size);
    case MEMORY_POLICY_BEST_FIT:
    default:
        errno = ENOTSUP;
        return -1;
    }
}

int memoryFree(MemoryManager *memory, MemoryPolicy policy, int start, int allocated_size)
{
    if (memory == NULL || start < 0 || allocated_size <= 0 ||
        start > MEMORY_SIZE - allocated_size)
    {
        errno = EINVAL;
        return -1;
    }

    if (policy == MEMORY_POLICY_BUDDY)
    {
        return freeBuddy(memory, start, allocated_size);
    }

    MemoryHole *previous = NULL;
    MemoryHole *current = memory->holes;
    while (current != NULL && current->start < start)
    {
        previous = current;
        current = current->next;
    }

    int end = start + allocated_size;
    if ((previous != NULL && previous->start + previous->size > start) ||
        (current != NULL && end > current->start))
    {
        errno = EINVAL;
        return -1;
    }

    MemoryHole *freed = malloc(sizeof(*freed));
    if (freed == NULL)
    {
        return -1;
    }
    freed->start = start;
    freed->size = allocated_size;
    freed->next = current;

    if (previous != NULL)
    {
        previous->next = freed;
    }
    else
    {
        memory->holes = freed;
    }

    if (previous != NULL && previous->start + previous->size == freed->start)
    {
        previous->size += freed->size;
        previous->next = freed->next;
        free(freed);
        freed = previous;
    }

    while (freed->next != NULL &&
           freed->start + freed->size == freed->next->start)
    {
        MemoryHole *next = freed->next;
        freed->size += next->size;
        freed->next = next->next;
        free(next);
    }

    return 0;
}

int memoryIsFullyFree(const MemoryManager *memory, MemoryPolicy policy)
{
    if (memory == NULL)
    {
        return 0;
    }

    if (policy == MEMORY_POLICY_BUDDY)
    {
        MemoryBuddyBlock *whole = memory->buddy_free[MEMORY_BUDDY_MAX_ORDER];
        if (whole == NULL || whole->start != 0 || whole->next != NULL)
        {
            return 0;
        }
        for (int order = 0; order < MEMORY_BUDDY_MAX_ORDER; ++order)
        {
            if (memory->buddy_free[order] != NULL)
            {
                return 0;
            }
        }
        return 1;
    }

    return memory->holes != NULL && memory->holes->start == 0 &&
           memory->holes->size == MEMORY_SIZE && memory->holes->next == NULL;
}

int memoryTotalFree(const MemoryManager *memory, MemoryPolicy policy)
{
    if (memory == NULL)
    {
        return -1;
    }

    int total = 0;
    if (policy == MEMORY_POLICY_BUDDY)
    {
        for (int order = 0; order <= MEMORY_BUDDY_MAX_ORDER; ++order)
        {
            int block_size = 1 << order;
            for (const MemoryBuddyBlock *block = memory->buddy_free[order];
                 block != NULL; block = block->next)
            {
                total += block_size;
            }
        }
        return total;
    }

    for (const MemoryHole *hole = memory->holes; hole != NULL; hole = hole->next)
    {
        total += hole->size;
    }
    return total;
}

int memoryLargestFree(const MemoryManager *memory, MemoryPolicy policy)
{
    if (memory == NULL)
    {
        return -1;
    }

    if (policy == MEMORY_POLICY_BUDDY)
    {
        for (int order = MEMORY_BUDDY_MAX_ORDER; order >= 0; --order)
        {
            if (memory->buddy_free[order] != NULL)
            {
                return 1 << order;
            }
        }
        return 0;
    }

    int largest = 0;
    for (const MemoryHole *hole = memory->holes; hole != NULL; hole = hole->next)
    {
        if (hole->size > largest)
        {
            largest = hole->size;
        }
    }
    return largest;
}

int memoryExternalFragmentation(const MemoryManager *memory, MemoryPolicy policy)
{
    int total = memoryTotalFree(memory, policy);
    int largest = memoryLargestFree(memory, policy);
    return total < 0 || largest < 0 ? -1 : total - largest;
}

int memoryInternalFragmentation(const MemoryManager *memory)
{
    return memory == NULL ? -1 : memory->internal_fragmentation;
}

int memoryRecordAllocation(MemoryManager *memory, int requested_size,
                           int allocated_size)
{
    if (memory == NULL || requested_size < 1 || allocated_size < requested_size)
    {
        errno = EINVAL;
        return -1;
    }
    memory->internal_fragmentation += allocated_size - requested_size;
    return 0;
}

int memoryRecordFree(MemoryManager *memory, int requested_size,
                     int allocated_size)
{
    if (memory == NULL || requested_size < 1 || allocated_size < requested_size ||
        memory->internal_fragmentation < allocated_size - requested_size)
    {
        errno = EINVAL;
        return -1;
    }
    memory->internal_fragmentation -= allocated_size - requested_size;
    return 0;
}

/*
 * Compaction bonus (contiguous policies only).
 * After the scheduler has slid every allocated block towards address 0,
 * all of the memory in [0, used_end) is allocated and everything from used_end
 * to the end is one single free hole. This replaces the old hole list with that
 * one hole. The next-fit cursor is left alone: it only moves on allocation.
 */
int memoryCompactHoles(MemoryManager *memory, int used_end)
{
    if (memory == NULL || used_end < 0 || used_end > MEMORY_SIZE)
    {
        errno = EINVAL;
        return -1;
    }

    MemoryHole *merged = NULL;
    if (used_end < MEMORY_SIZE)
    {
        merged = malloc(sizeof(*merged));
        if (merged == NULL)
        {
            return -1; /* nothing was changed */
        }
        merged->start = used_end;
        merged->size = MEMORY_SIZE - used_end;
        merged->next = NULL;
    }

    MemoryHole *hole = memory->holes;
    while (hole != NULL)
    {
        MemoryHole *next = hole->next;
        free(hole);
        hole = next;
    }
    memory->holes = merged;
    return 0;
}

int memoryLogInit(int enabled)
{
    if (!enabled)
    {
        return 0;
    }

    memoryLogClose();
    memory_log = fopen("memory.log", "w");
    return memory_log == NULL ? -1 : 0;
}

int memoryLogAllocation(int time, int requested_size, int process_id,
                        int start, int allocated_size)
{
    if (memory_log == NULL || allocated_size <= 0)
    {
        errno = EINVAL;
        return -1;
    }

    if (fprintf(memory_log,
                "At time %d allocated %d bytes for process %d from %d to %d\n",
                time, requested_size, process_id, start,
                start + allocated_size - 1) < 0 ||
        fflush(memory_log) == EOF)
    {
        return -1;
    }
    return 0;
}

int memoryLogFree(int time, int requested_size, int process_id,
                  int start, int allocated_size)
{
    if (memory_log == NULL || allocated_size <= 0)
    {
        errno = EINVAL;
        return -1;
    }

    if (fprintf(memory_log,
                "At time %d freed %d bytes from process %d from %d to %d\n",
                time, requested_size, process_id, start,
                start + allocated_size - 1) < 0 ||
        fflush(memory_log) == EOF)
    {
        return -1;
    }
    return 0;
}

void memoryLogClose(void)
{
    if (memory_log != NULL)
    {
        fclose(memory_log);
        memory_log = NULL;
    }
}