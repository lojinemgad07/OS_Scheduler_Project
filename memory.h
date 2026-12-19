#ifndef MEMORY_H
#define MEMORY_H

#include <stdio.h>

#define MEMORY_SIZE 1024
#define MEMORY_MAX_REQUEST 256
#define MEMORY_BUDDY_MAX_ORDER 10

struct PCB;

typedef enum
{
    MEMORY_BONUS_NONE = 0,
    MEMORY_BONUS_COMPACTION = 1,
    MEMORY_BONUS_SWAPPING = 2,
    MEMORY_BONUS_BOTH = 3
} MemoryBonusMode;

typedef enum
{
    MEMORY_POLICY_NONE = 0,
    MEMORY_POLICY_WORST_FIT = 1,
    MEMORY_POLICY_NEXT_FIT = 2,
    MEMORY_POLICY_BUDDY = 3,
    MEMORY_POLICY_BEST_FIT = 4
} MemoryPolicy;

typedef struct MemoryHole
{
    int start;
    int size;
    struct MemoryHole *next;
} MemoryHole;

typedef struct MemoryBuddyBlock
{
    int start;
    struct MemoryBuddyBlock *next;
} MemoryBuddyBlock;

typedef struct
{
    MemoryHole *holes;  /* Sorted free holes for contiguous policies. */
    int next_fit_start; /* Shared cursor for the Next Fit policy. */
    MemoryBuddyBlock *buddy_free[MEMORY_BUDDY_MAX_ORDER + 1];
    int internal_fragmentation;
    MemoryBonusMode bonus_mode;
} MemoryManager;

int memoryInit(MemoryManager *memory);
void memoryDestroy(MemoryManager *memory);

/* Return 0 on success, 1 when no hole fits, and -1 on error. */
int memoryAllocate(MemoryManager *memory, MemoryPolicy policy,
                   int requested_size, int *start, int *allocated_size);
int memoryFree(MemoryManager *memory, MemoryPolicy policy, int start, int allocated_size);
int memoryCompact(MemoryManager *memory, MemoryPolicy policy,
                  struct PCB *processes, int now, FILE *compaction_log);
int memoryIsFullyFree(const MemoryManager *memory, MemoryPolicy policy);

/* Fragmentation metrics are measured after the selected second's memory events. */
int memoryTotalFree(const MemoryManager *memory, MemoryPolicy policy);
int memoryLargestFree(const MemoryManager *memory, MemoryPolicy policy);
int memoryExternalFragmentation(const MemoryManager *memory, MemoryPolicy policy);
int memoryInternalFragmentation(const MemoryManager *memory);
int memoryRecordAllocation(MemoryManager *memory, int requested_size,
                           int allocated_size);
int memoryRecordFree(MemoryManager *memory, int requested_size,
                     int allocated_size);

/* memory.log is opened/truncated only when enabled (RR). */
int memoryLogInit(int enabled);
int memoryLogAllocation(int time, int requested_size, int process_id,
                        int start, int allocated_size);
int memoryLogFree(int time, int requested_size, int process_id,
                  int start, int allocated_size);
void memoryLogClose(void);

#endif