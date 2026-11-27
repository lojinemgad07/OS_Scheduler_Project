#include "resource_manager.h"
#include "process_control.h"
#include "hpf_heap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

static Resource *resourceHead = NULL;


// Search List B using the resource ID.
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


// Find an existing resource or create a new node.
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


// Recalculate the effective priority of the resource holder.
static void updateInheritance(Resource *resource, HPFHeap *heap)
{
    if (resource == NULL || resource->holder == NULL)
        return;

    PCB *holder = resource->holder;

    int bestPriority = holder->original_priority;

    // Check all processes waiting for this resource.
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

    // Update priority and heap only if priority changed.
    if (holder->effective_priority != bestPriority)
    {
        holder->effective_priority = bestPriority;

        // Updates the holder if it is currently in the READY heap.
        heapUpdatePriority(heap, holder);
    }
}


// Capture a resource or block the requesting process.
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

    // CASE 1: Resource is free.
    if (resource->holder == NULL)
    {
        resource->holder = process;
        return 0;
    }

    // Prevent a process from capturing the same resource twice.
    if (resource->holder == process)
    {
        errno = EINVAL;
        return -1;
    }

    // CASE 2: Resource is occupied.

    BlockedNode *node = malloc(sizeof(BlockedNode));

    if (node == NULL)
    {
        perror("malloc blocked node");
        return -1;
    }

    node->process = process;

    // Block the requesting process.
    if (blockProcess(process) == -1)
    {
        free(node);
        return -1;
    }

    // Add it to the resource's waiting list.
    node->next = resource->waiting_head;
    resource->waiting_head = node;

    // The holder inherits the best waiting priority.
    updateInheritance(resource, heap);

    return 0;
}


// Release a resource and transfer it to the highest-priority waiter.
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

    // Find the highest-priority blocked process.
    // Smaller priority number = higher priority.
    // Smaller process ID breaks priority ties.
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

    // CASE 1: Nobody is waiting.
    if (bestNode == NULL)
    {
        resource->holder = NULL;
    }
    else
    {
        // CASE 2: Transfer ownership to the best waiter.
        PCB *newHolder = bestNode->process;

        // Remove the selected node from the waiting list.
        if (bestPrevious == NULL)
            resource->waiting_head = bestNode->next;
        else
            bestPrevious->next = bestNode->next;

        // Transfer ownership before unblocking.
        resource->holder = newHolder;

        if (unblockProcess(newHolder) == -1)
        {
            // Restore the original waiting list and ownership.
            if (bestPrevious == NULL)
                resource->waiting_head = bestNode;
            else
                bestPrevious->next = bestNode;

            resource->holder = oldHolder;

            return -1;
        }

        free(bestNode);

        // The new holder inherits from any remaining waiters.
        updateInheritance(resource, heap);
    }

    // Restore the old holder's original priority.
    if (oldHolder->effective_priority != oldHolder->original_priority)
    {
        oldHolder->effective_priority = oldHolder->original_priority;

        // Update its position if it is in the READY heap.
        heapUpdatePriority(heap, oldHolder);
    }

    return 0;
}


// Main resource-event handler.
// Called on every scheduler pass.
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

    /*
       PASS 1: Process releases first.
    */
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

    /*
       PASS 2: Process captures.
    */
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

            // The request has been handled,
            // even if the process became BLOCKED.
            e->capture_handled = 1;

            // Stop processing events for a blocked process.
            if (running->state != RUNNING)
                return;
        }
    }
}


// Free List B and all its waiting-list nodes.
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



/* ============================================================
   Algorithm 4: AGING-AWARE RESOURCE MANAGEMENT
   ============================================================ */

// Calculate the best inherited priority for a process.
// Returns original/aging baseline if no inheritance is active.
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


// Recalculate a process's effective priority.
// READY uses aging priority; RUNNING uses original priority.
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


// Return the priority used for comparing a RUNNING process.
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


// Algorithm 4 inheritance update for one resource.
static void updateInheritanceAging(Resource *resource, HPFHeap *heap)
{
    if (resource == NULL || resource->holder == NULL)
        return;

    resourceAgingRefreshPriority(resource->holder, heap);
}


// Capture a resource using Algorithm 4.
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


// Release a resource using Algorithm 4.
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

    // Recalculate old holder across ALL resources it may still hold.
    resourceAgingRefreshPriority(oldHolder, heap);

    return 0;
}


// Main Algorithm 4 resource-event handler.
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

    // Process releases before captures.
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

    // Process captures.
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
