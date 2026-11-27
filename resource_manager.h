#ifndef RESOURCE_MANAGER_H
#define RESOURCE_MANAGER_H


#include "scheduler_policy.h"
#include "hpf_heap.h"

// A node representing a process waiting for a resource.
typedef struct BlockedNode
{
    PCB *process;
    struct BlockedNode *next;
} BlockedNode;


// A node representing one unique resource.
typedef struct Resource
{
    char id[32];

    PCB *holder;

    BlockedNode *waiting_head;

    struct Resource *next;
} Resource;


// Main resource-management function.
// Called through hpf.c when HPF is selected.
void resourceHandleEvents(PCB *running,PCB *processes,SchedulerResourceEvent *events,int now,HPFHeap *heap);


// Free all dynamically allocated resource structures.
void resourceCleanup(void);


/* Algorithm 4: aging-aware resource management. */
void resourceHandleEventsAging(
    PCB *running,
    PCB *processes,
    SchedulerResourceEvent *events,
    int now,
    HPFHeap *heap
);

void resourceAgingRefreshPriority(PCB *process, HPFHeap *heap);

int resourceAgingRunningPriority(PCB *process);



#endif
