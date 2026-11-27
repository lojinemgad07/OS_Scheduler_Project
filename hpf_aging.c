
#include "hpf_aging.h"
#include "hpf_heap.h"
#include "resource_manager.h"

#include <stdio.h>
#include <stdlib.h>

static HPFHeap agingReadyHeap = {0};


// Called when a new process arrives.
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


// Return the highest-priority READY process.
PCB *hpfAgingSelectNext(PCB *processes, int now)
{
    (void)processes;
    (void)now;

    return heapPeek(&agingReadyHeap);
}


// Called after the process becomes RUNNING.
void hpfAgingDispatched(PCB *process)
{
    if (process == NULL)
        return;

    PCB *top = heapPeek(&agingReadyHeap);

    if (top != process)
    {
        fprintf(stderr,
                "HPF Aging: Dispatched process does not match heap root\n");
        exit(EXIT_FAILURE);
    }

    heapPop(&agingReadyHeap);

    // Dispatch ends the current READY aging period.
    process->aging_priority = process->original_priority;
    process->ready_since = -1;

    // Recalculate priority using the RUNNING inheritance rule.
    resourceAgingRefreshPriority(process, &agingReadyHeap);
}


// Check whether a READY process should preempt the RUNNING process.
int hpfAgingShouldPreempt(PCB *running, PCB *processes, int now)
{
    (void)processes;
    (void)now;

    if (running == NULL)
        return 0;

    PCB *best = heapPeek(&agingReadyHeap);

    if (best == NULL)
        return 0;

    /*
       READY process:
       effective_priority = better of aging and inherited priority.

       RUNNING process:
       original priority unless it inherits a better priority.
    */
    int runningPriority =
        resourceAgingRunningPriority(running);

    return best->effective_priority < runningPriority;
}


// Called when a RUNNING process is preempted.
void hpfAgingPreempted(PCB *process)
{
    if (process == NULL)
        return;

    // ready_since is assigned by scheduler.c.
    process->aging_priority = process->original_priority;

    resourceAgingRefreshPriority(process, &agingReadyHeap);

    if (heapInsert(&agingReadyHeap, process) == -1)
    {
        fprintf(stderr, "HPF Aging: Failed to insert preempted process\n");
        exit(EXIT_FAILURE);
    }
}


// Called when a blocked process becomes READY.
void hpfAgingUnblocked(PCB *process)
{
    if (process == NULL)
        return;

    // ready_since is assigned by scheduler.c.
    process->aging_priority = process->original_priority;
    resourceAgingRefreshPriority(process, &agingReadyHeap);

    if (heapInsert(&agingReadyHeap, process) == -1)
    {
        fprintf(stderr, "HPF Aging: Failed to insert unblocked process\n");
        exit(EXIT_FAILURE);
    }
}


// Update aging priorities of all READY processes.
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

            // Recalculate inheritance and update this process in the heap.
            resourceAgingRefreshPriority(p, &agingReadyHeap);
        }
    }
}


// Handle resource events using the Algorithm 4 resource functions.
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


// Free Algorithm 4's heap and resource structures.
void hpfAgingCleanup(void)
{
    heapFree(&agingReadyHeap);
    resourceCleanup();
}
