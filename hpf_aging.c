
#include "hpf_aging.h"
#include "hpf_heap.h"
#include "resource_manager.h"

#include <stdio.h>
#include <stdlib.h>

static HPFHeap agingReadyHeap = {0};


void hpfAgingArrived(PCB *process)
{
    if (process == NULL)
        return;

    process->aging_priority = process->original_priority;
    process->effective_priority = process->original_priority;

    if (heapInsert(&agingReadyHeap, process) == -1)
    {
        fprintf(stderr, "HPF Aging: Failed to insert arriving process\n");
        exit(EXIT_FAILURE);
    }
}


PCB *hpfAgingSelectNext(PCB *processes, int now)
{
    (void)processes;
    (void)now;

    return heapPeek(&agingReadyHeap);
}


void hpfAgingDispatched(PCB *process)
{
    if (process == NULL)
        return;

    if (heapRemove(&agingReadyHeap, process) == -1)
    {
        fprintf(stderr,
                "HPF Aging: Dispatched process is not in the ready heap\n");
        exit(EXIT_FAILURE);
    }

    process->aging_priority = process->original_priority;
    process->ready_since = -1;

    resourceAgingRefreshPriority(process, &agingReadyHeap);
}


int hpfAgingShouldPreempt(PCB *running, PCB *processes, int now)
{
    (void)processes;
    (void)now;

    if (running == NULL)
        return 0;

    PCB *best = heapPeek(&agingReadyHeap);

    if (best == NULL)
        return 0;

    int runningPriority =
        resourceAgingRunningPriority(running);

    return best->effective_priority < runningPriority;
}


void hpfAgingPreempted(PCB *process)
{
    if (process == NULL)
        return;

    process->aging_priority = process->original_priority;

    resourceAgingRefreshPriority(process, &agingReadyHeap);

    if (heapInsert(&agingReadyHeap, process) == -1)
    {
        fprintf(stderr, "HPF Aging: Failed to insert preempted process\n");
        exit(EXIT_FAILURE);
    }
}


void hpfAgingUnblocked(PCB *process)
{
    if (process == NULL)
        return;

    process->aging_priority = process->original_priority;
    resourceAgingRefreshPriority(process, &agingReadyHeap);

    if (heapInsert(&agingReadyHeap, process) == -1)
    {
        fprintf(stderr, "HPF Aging: Failed to insert unblocked process\n");
        exit(EXIT_FAILURE);
    }
}


void hpfAgingUpdatePriorities(PCB *processes, int now)
{
    for (PCB *p = processes; p != NULL; p = p->next)
    {
        if (p->state != READY || p->ready_since < 0)
            continue;

        int waiting = now - p->ready_since;

        if (waiting < 0)
            waiting = 0;

        int bonus = 0;

        if (waiting >= 20)
            bonus = 1 + (waiting - 20) / 5;

        int newAgingPriority = p->original_priority - bonus;

        if (newAgingPriority < 0)
            newAgingPriority = 0;

        if (p->aging_priority != newAgingPriority)
        {
            p->aging_priority = newAgingPriority;

            resourceAgingRefreshPriority(p, &agingReadyHeap);
        }
    }
}


void hpfAgingHandleResourceEvents(
    PCB *running,
    PCB *processes,
    SchedulerResourceEvent *events,
    int now)
{
    resourceHandleEventsAging(
        running,
        processes,
        events,
        now,
        &agingReadyHeap
    );
}


void hpfAgingCleanup(void)
{
    heapFree(&agingReadyHeap);
    resourceCleanup();
}
