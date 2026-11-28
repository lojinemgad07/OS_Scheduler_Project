#ifndef RESOURCE_MANAGER_H
#define RESOURCE_MANAGER_H


#include "scheduler_policy.h"
#include "hpf_heap.h"

typedef struct BlockedNode
{
    PCB *process;
    struct BlockedNode *next;
} BlockedNode;


typedef struct Resource
{
    char id[32];

    PCB *holder;

    BlockedNode *waiting_head;

    struct Resource *next;
} Resource;



void resourceHandleEvents(PCB *running,PCB *processes,SchedulerResourceEvent *events,int now,HPFHeap *heap);


void resourceCleanup(void);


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
