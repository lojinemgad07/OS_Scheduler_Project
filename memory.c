#include "memory.h"
#include "process.h"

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

    *start = best->start;
    *allocated_size = requested_size;
    best->start += requested_size;
    best->size -= requested_size;

    if (best->size == 0)
    {
        MemoryHole **link = &memory->holes;
        while (*link != best)
        {
            link = &(*link)->next;
        }
        *link = best->next;
        free(best);
    }
    return 0;
}

static int allocateNextFit(MemoryManager *memory, int requested_size,
                           int *start, int *allocated_size)
{
    MemoryHole *chosen = NULL;
    MemoryHole *chosen_prev = NULL;

    /* Find the first hole whose starting address >= next_fit_start. */
    MemoryHole *prev_after = NULL;
    MemoryHole *first_after = memory->holes;
    while (first_after != NULL && first_after->start < memory->next_fit_start)
    {
        prev_after = first_after;
        first_after = first_after->next;
    }

    /* Pass 1: examine holes at or after next_fit_start in increasing order. */
    for (MemoryHole *h = first_after, *p = prev_after;
         h != NULL; p = h, h = h->next)
    {
        if (h->size >= requested_size)
        {
            chosen = h;
            chosen_prev = p;
            break;
        }
    }

    /* Pass 2: wrap around from address 0 up to first_after using full hole sizes. */
    if (chosen == NULL)
    {
        for (MemoryHole *h = memory->holes, *p = NULL;
             h != first_after; p = h, h = h->next)
        {
            if (h->size >= requested_size)
            {
                chosen = h;
                chosen_prev = p;
                break;
            }
        }
    }

    if (chosen == NULL)
    {
        /* Failed allocation leaves next_fit_start unchanged. */
        return 1;
    }

    *start = chosen->start;
    *allocated_size = requested_size;
    chosen->start += requested_size;
    chosen->size -= requested_size;

    if (chosen->size == 0)
    {
        if (chosen_prev != NULL)
        {
            chosen_prev->next = chosen->next;
        }
        else
        {
            memory->holes = chosen->next;
        }
        free(chosen);
    }

    int next_addr = *start + *allocated_size;
    memory->next_fit_start = (next_addr >= MEMORY_SIZE) ? 0 : next_addr;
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

static int compareAllocatedByStart(const void *a, const void *b)
{
    const PCB *pa = *(const PCB *const *)a;
    const PCB *pb = *(const PCB *const *)b;
    return (pa->memory_start > pb->memory_start) -
           (pa->memory_start < pb->memory_start);
}

int memoryCompact(MemoryManager *memory, MemoryPolicy policy,
                  PCB *processes, int now, FILE *compaction_log)
{
    if (memory == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    if (policy == MEMORY_POLICY_BUDDY || policy == MEMORY_POLICY_NONE)
    {
        return 0;
    }

    size_t count = 0;
    for (PCB *p = processes; p != NULL; p = p->next)
    {
        if (p->memory_allocated && p->memory_block_size > 0)
        {
            count++;
        }
    }

    PCB **allocated = NULL;
    if (count > 0)
    {
        allocated = malloc(count * sizeof(*allocated));
        if (allocated == NULL)
        {
            return -1;
        }
        size_t idx = 0;
        for (PCB *p = processes; p != NULL; p = p->next)
        {
            if (p->memory_allocated && p->memory_block_size > 0)
            {
                allocated[idx++] = p;
            }
        }
        qsort(allocated, count, sizeof(*allocated), compareAllocatedByStart);
    }

    int cursor = 0;
    int moved = 0;
    for (size_t i = 0; i < count; ++i)
    {
        PCB *p = allocated[i];
        if (p->memory_start != cursor)
        {
            int old_start = p->memory_start;
            int old_end = p->memory_end;
            p->memory_start = cursor;
            p->memory_end = cursor + p->memory_block_size - 1;
            moved = 1;

            if (compaction_log != NULL)
            {
                fprintf(compaction_log,
                        "At time %d compacted process %d from %d-%d to %d-%d\n",
                        now, p->id, old_start, old_end,
                        p->memory_start, p->memory_end);
            }
        }
        cursor += p->memory_block_size;
    }
    free(allocated);

    if (cursor < MEMORY_SIZE)
    {
        MemoryHole *single = malloc(sizeof(*single));
        if (single == NULL)
        {
            return -1;
        }
        single->start = cursor;
        single->size = MEMORY_SIZE - cursor;
        single->next = NULL;

        MemoryHole *hole = memory->holes;
        while (hole != NULL)
        {
            MemoryHole *next = hole->next;
            free(hole);
            hole = next;
        }
        memory->holes = single;
    }
    else
    {
        MemoryHole *hole = memory->holes;
        while (hole != NULL)
        {
            MemoryHole *next = hole->next;
            free(hole);
            hole = next;
        }
        memory->holes = NULL;
    }

    if (policy == MEMORY_POLICY_NEXT_FIT)
    {
        memory->next_fit_start = (cursor < MEMORY_SIZE) ? cursor : 0;
    }

    if (moved && compaction_log != NULL)
    {
        fflush(compaction_log);
    }

    return moved;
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