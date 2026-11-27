#include "hpf.h"
#include "hpf_heap.h"
#include "resource_manager.h"

#include <stdio.h>
#include <stdlib.h>

static HPFHeap readyHeap = {0};

void hpfArrived(PCB *process)
{
    if (heapInsert(&readyHeap, process) == -1)
    {
        fprintf(stderr, "HPF: Failed to insert arriving process\n");
        exit(EXIT_FAILURE);
    }
}

PCB *hpfSelectNext(PCB *processes, int now)
{
    (void)processes;
    (void)now;

    return heapPeek(&readyHeap);
}


void hpfDispatched(PCB *process)
{
    PCB *top = heapPeek(&readyHeap);

    if (top != process)
    {
        fprintf(stderr, "HPF: Dispatched process does not match heap root\n");
        exit(EXIT_FAILURE);
    }

    heapPop(&readyHeap);
}

int hpfShouldPreempt(PCB *running, PCB *processes, int now)
{
    (void)processes;
    (void)now;

    if (running == NULL)
        return 0;

    PCB *best = heapPeek(&readyHeap);

    if (best == NULL)
        return 0;

    return best->effective_priority < running->effective_priority;
}

void hpfPreempted(PCB *process)
{
    if (heapInsert(&readyHeap, process) == -1)
    {
        fprintf(stderr, "HPF: Failed to insert preempted process\n");
        exit(EXIT_FAILURE);
    }
}

void hpfUnblocked(PCB *process)
{
    if (heapInsert(&readyHeap, process) == -1)
    {
        fprintf(stderr, "HPF: Failed to insert unblocked process\n");
        exit(EXIT_FAILURE);
    }
}

void hpfUpdatePriority(PCB *process, int newPriority)
{
    if (process == NULL)
        return;

    if (process->effective_priority == newPriority)
        return;

    process->effective_priority = newPriority;

    heapUpdatePriority(&readyHeap, process);
}

void hpfHandleResourceEvents(PCB *running, PCB *processes,SchedulerResourceEvent *events, int now)
{
    resourceHandleEvents(running,processes,events,now,&readyHeap);
}

void hpfCleanup(void)
{
    heapFree(&readyHeap);
    resourceCleanup();

}
