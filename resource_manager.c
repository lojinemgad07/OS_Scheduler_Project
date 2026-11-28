#include "resource_manager.h"
#include "process_control.h"
#include "hpf_heap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

static Resource *resourceHead = NULL;


static Resource *findResource(const char *id)
{
    if (id == NULL)
        return NULL;

    Resource *current = resourceHead;

    while (current != NULL)
    {
        if (strcmp(current->id, id) == 0)
            return current;

        current = current->next;
    }

    return NULL;
}


static Resource *getOrCreateResource(const char *id)
{
    if (id == NULL || strlen(id) >= sizeof(((Resource *)0)->id))
    {
        errno = EINVAL;
        return NULL;
    }

    Resource *resource = findResource(id);

    if (resource != NULL)
        return resource;

    resource = malloc(sizeof(Resource));

    if (resource == NULL)
    {
        perror("malloc resource");
        return NULL;
    }

    strcpy(resource->id, id);

    resource->holder = NULL;
    resource->waiting_head = NULL;

    resource->next = resourceHead;
    resourceHead = resource;

    return resource;
}


static void updateInheritance(Resource *resource, HPFHeap *heap)
{
    if (resource == NULL || resource->holder == NULL)
        return;

    PCB *holder = resource->holder;

    int bestPriority = holder->original_priority;

    BlockedNode *current = resource->waiting_head;

    while (current != NULL)
    {
        PCB *waitingProcess = current->process;

        if (waitingProcess != NULL &&
            waitingProcess->state == BLOCKED &&
            waitingProcess->effective_priority < bestPriority)
        {
            bestPriority = waitingProcess->effective_priority;
        }

        current = current->next;
    }

    if (holder->effective_priority != bestPriority)
    {
        holder->effective_priority = bestPriority;

        heapUpdatePriority(heap, holder);
    }
}


static int captureResource(
    PCB *process,
    const char *resource_id,
    HPFHeap *heap)
{
    if (process == NULL || resource_id == NULL || heap == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    Resource *resource = getOrCreateResource(resource_id);

    if (resource == NULL)
        return -1;

    if (resource->holder == NULL)
    {
        resource->holder = process;
        return 0;
    }

    if (resource->holder == process)
    {
        errno = EINVAL;
        return -1;
    }


    BlockedNode *node = malloc(sizeof(BlockedNode));

    if (node == NULL)
    {
        perror("malloc blocked node");
        return -1;
    }

    node->process = process;

    if (blockProcess(process) == -1)
    {
        free(node);
        return -1;
    }

    node->next = resource->waiting_head;
    resource->waiting_head = node;

    updateInheritance(resource, heap);

    return 0;
}


static int releaseResource(
    PCB *process,
    const char *resource_id,
    HPFHeap *heap)
{
    if (process == NULL || resource_id == NULL || heap == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    Resource *resource = findResource(resource_id);

    if (resource == NULL || resource->holder != process)
    {
        errno = EINVAL;
        return -1;
    }

    BlockedNode *bestNode = NULL;
    BlockedNode *bestPrevious = NULL;

    BlockedNode *previous = NULL;
    BlockedNode *current = resource->waiting_head;

   
    while (current != NULL)
    {
        PCB *candidate = current->process;

        if (candidate != NULL && candidate->state == BLOCKED)
        {
            if (bestNode == NULL ||
                candidate->effective_priority <
                    bestNode->process->effective_priority ||
                (candidate->effective_priority ==
                    bestNode->process->effective_priority &&
                 candidate->id < bestNode->process->id))
            {
                bestNode = current;
                bestPrevious = previous;
            }
        }

        previous = current;
        current = current->next;
    }

    PCB *oldHolder = process;

    if (bestNode == NULL)
    {
        resource->holder = NULL;
    }
    else
    {
        PCB *newHolder = bestNode->process;

        if (bestPrevious == NULL)
            resource->waiting_head = bestNode->next;
        else
            bestPrevious->next = bestNode->next;

        resource->holder = newHolder;

        if (unblockProcess(newHolder) == -1)
        {
            if (bestPrevious == NULL)
                resource->waiting_head = bestNode;
            else
                bestPrevious->next = bestNode;

            resource->holder = oldHolder;

            return -1;
        }

        free(bestNode);

        updateInheritance(resource, heap);
    }

    if (oldHolder->effective_priority != oldHolder->original_priority)
    {
        oldHolder->effective_priority = oldHolder->original_priority;

        heapUpdatePriority(heap, oldHolder);
    }

    return 0;
}


void resourceHandleEvents(
    PCB *running,
    PCB *processes,
    SchedulerResourceEvent *events,
    int now,
    HPFHeap *heap)
{
    (void)processes;
    (void)now;

    if (running == NULL || heap == NULL ||
        running->state != RUNNING)
        return;


    for (SchedulerResourceEvent *e = events;
         e != NULL;
         e = e->next)
    {
        if (e->event.pid != running->id)
            continue;

        if (!e->capture_handled || e->release_handled)
            continue;

        if (running->executed_time >= e->event.release_time)
        {
            if (releaseResource(
                    running,
                    e->event.resource_id,
                    heap) == -1)
            {
                perror("releaseResource");
                return;
            }

            e->release_handled = 1;
        }
    }


    for (SchedulerResourceEvent *e = events;
         e != NULL;
         e = e->next)
    {
        if (e->event.pid != running->id)
            continue;

        if (e->capture_handled)
            continue;

        if (running->executed_time >= e->event.capture_time)
        {
            if (captureResource(
                    running,
                    e->event.resource_id,
                    heap) == -1)
            {
                perror("captureResource");
                return;
            }

            e->capture_handled = 1;

            if (running->state != RUNNING)
                return;
        }
    }
}


void resourceCleanup(void)
{
    Resource *current = resourceHead;

    while (current != NULL)
    {
        Resource *nextResource = current->next;

        BlockedNode *waiter = current->waiting_head;

        while (waiter != NULL)
        {
            BlockedNode *nextWaiter = waiter->next;

            free(waiter);

            waiter = nextWaiter;
        }

        free(current);

        current = nextResource;
    }

    resourceHead = NULL;
}




static int resourceAgingBestPriority(PCB *process, int basePriority)
{
    int bestPriority = basePriority;

    for (Resource *r = resourceHead; r != NULL; r = r->next)
    {
        if (r->holder != process)
            continue;

        for (BlockedNode *b = r->waiting_head;
             b != NULL;
             b = b->next)
        {
            PCB *waiter = b->process;

            if (waiter != NULL &&
                waiter->state == BLOCKED &&
                waiter->effective_priority < bestPriority)
            {
                bestPriority = waiter->effective_priority;
            }
        }
    }

    return bestPriority;
}



void resourceAgingRefreshPriority(PCB *process, HPFHeap *heap)
{
    if (process == NULL)
        return;

    int basePriority;

    if (process->state == READY)
        basePriority = process->aging_priority;
    else
        basePriority = process->original_priority;

    int newPriority =
        resourceAgingBestPriority(process, basePriority);

    if (process->effective_priority != newPriority)
    {
        process->effective_priority = newPriority;

        if (process->state == READY && heap != NULL)
            heapUpdatePriority(heap, process);
    }
}


int resourceAgingRunningPriority(PCB *process)
{
    if (process == NULL)
        return 0;

    int inheritedPriority =
        resourceAgingBestPriority(
            process,
            process->original_priority
        );

    return inheritedPriority;
}


static void updateInheritanceAging(Resource *resource, HPFHeap *heap)
{
    if (resource == NULL || resource->holder == NULL)
        return;

    resourceAgingRefreshPriority(resource->holder, heap);
}


static int captureResourceAging(
    PCB *process,
    const char *resource_id,
    HPFHeap *heap)
{
    if (process == NULL || resource_id == NULL || heap == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    Resource *resource = getOrCreateResource(resource_id);

    if (resource == NULL)
        return -1;

    if (resource->holder == NULL)
    {
        resource->holder = process;
        return 0;
    }

    if (resource->holder == process)
    {
        errno = EINVAL;
        return -1;
    }

    BlockedNode *node = malloc(sizeof(BlockedNode));

    if (node == NULL)
    {
        perror("malloc blocked node");
        return -1;
    }

    node->process = process;

    if (blockProcess(process) == -1)
    {
        free(node);
        return -1;
    }

    node->next = resource->waiting_head;
    resource->waiting_head = node;

    updateInheritanceAging(resource, heap);

    return 0;
}


static int releaseResourceAging(
    PCB *process,
    const char *resource_id,
    HPFHeap *heap)
{
    if (process == NULL || resource_id == NULL || heap == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    Resource *resource = findResource(resource_id);

    if (resource == NULL || resource->holder != process)
    {
        errno = EINVAL;
        return -1;
    }

    BlockedNode *bestNode = NULL;
    BlockedNode *bestPrevious = NULL;

    BlockedNode *previous = NULL;
    BlockedNode *current = resource->waiting_head;

    while (current != NULL)
    {
        PCB *candidate = current->process;

        if (candidate != NULL && candidate->state == BLOCKED)
        {
            if (bestNode == NULL ||
                candidate->effective_priority <
                    bestNode->process->effective_priority ||
                (candidate->effective_priority ==
                    bestNode->process->effective_priority &&
                 candidate->id < bestNode->process->id))
            {
                bestNode = current;
                bestPrevious = previous;
            }
        }

        previous = current;
        current = current->next;
    }

    PCB *oldHolder = process;

    if (bestNode == NULL)
    {
        resource->holder = NULL;
    }
    else
    {
        PCB *newHolder = bestNode->process;

        if (bestPrevious == NULL)
            resource->waiting_head = bestNode->next;
        else
            bestPrevious->next = bestNode->next;

        resource->holder = newHolder;

        if (unblockProcess(newHolder) == -1)
        {
            if (bestPrevious == NULL)
                resource->waiting_head = bestNode;
            else
                bestPrevious->next = bestNode;

            resource->holder = oldHolder;
            return -1;
        }

        free(bestNode);

        updateInheritanceAging(resource, heap);
    }

    resourceAgingRefreshPriority(oldHolder, heap);

    return 0;
}


void resourceHandleEventsAging(
    PCB *running,
    PCB *processes,
    SchedulerResourceEvent *events,
    int now,
    HPFHeap *heap)
{
    (void)processes;
    (void)now;

    if (running == NULL || heap == NULL ||
        running->state != RUNNING)
        return;

    for (SchedulerResourceEvent *e = events;
         e != NULL;
         e = e->next)
    {
        if (e->event.pid != running->id)
            continue;

        if (!e->capture_handled || e->release_handled)
            continue;

        if (running->executed_time >= e->event.release_time)
        {
            if (releaseResourceAging(
                    running,
                    e->event.resource_id,
                    heap) == -1)
            {
                perror("releaseResourceAging");
                return;
            }

            e->release_handled = 1;
        }
    }

    for (SchedulerResourceEvent *e = events;
         e != NULL;
         e = e->next)
    {
        if (e->event.pid != running->id)
            continue;

        if (e->capture_handled)
            continue;

        if (running->executed_time >= e->event.capture_time)
        {
            if (captureResourceAging(
                    running,
                    e->event.resource_id,
                    heap) == -1)
            {
                perror("captureResourceAging");
                return;
            }

            e->capture_handled = 1;

            if (running->state != RUNNING)
                return;
        }
    }
}
