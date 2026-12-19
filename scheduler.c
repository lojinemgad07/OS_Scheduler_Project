#include "headers.h"
#include "process.h"
#include "process_control.h"
#include "ipc.h"
#include "scheduler_policy.h"
#include "logger.h"
#include "memory.h"

#include <errno.h>
#include <limits.h>
#include <sys/msg.h>
#include <sys/wait.h>

__attribute__((weak)) void processArrived(PCB *process, SchedulingAlgorithm algorithm)
{
    (void)process;
    (void)algorithm;
}

__attribute__((weak)) PCB *selectNextProcess(PCB *processes, SchedulingAlgorithm algorithm, int now, int quantum)
{
    (void)processes;
    (void)algorithm;
    (void)now;
    (void)quantum;
    return NULL;
}

__attribute__((weak)) void processDispatched(PCB *process, SchedulingAlgorithm algorithm)
{
    (void)process;
    (void)algorithm;
}

__attribute__((weak)) int shouldPreempt(PCB *running, PCB *processes, SchedulingAlgorithm algorithm, int now, int quantum, int quantum_used)
{
    (void)running;
    (void)processes;
    (void)algorithm;
    (void)now;
    (void)quantum;
    (void)quantum_used;
    return 0;
}

__attribute__((weak)) void processPreempted(PCB *process, SchedulingAlgorithm algorithm)
{
    (void)process;
    (void)algorithm;
}

__attribute__((weak)) void processUnblocked(PCB *process, SchedulingAlgorithm algorithm)
{
    (void)process;
    (void)algorithm;
}

__attribute__((weak)) void handleResourceEvents(
    PCB *running,
    PCB *processes,
    SchedulerResourceEvent *events,
    int now,
    SchedulingAlgorithm algorithm)
{
    (void)running;
    (void)processes;
    (void)events;
    (void)now;
    (void)algorithm;
}
__attribute__((weak)) void policyCleanup(SchedulingAlgorithm algorithm)
{
    (void)algorithm;
}

#define SWAP_WAIT_THRESHOLD 3
static FILE *swap_log = NULL;

/* Compaction bonus */
static FILE *compaction_log = NULL;
static PCB **process_list_head = NULL; /* points at main()'s process list head */

// for the mem queue
typedef struct MemoryWaitNode
{
    PCB *process;
    struct MemoryWaitNode *next;
} MemoryWaitNode;

static volatile sig_atomic_t stop_requested;

static void requestStop(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static PCB *findProcess(PCB *head, int id)
{
    for (PCB *p = head; p; p = p->next)
    {
        if (p->id == id)
        {
            return p;
        }
    }

    return NULL;
}

static int receiveMessages(int qid, PCB **head, PCB **tail, SchedulerResourceEvent **resource_head, int *input_ended, int *arrival_watermark, SchedulingAlgorithm algorithm)
{
    (void)algorithm;
    SchedulerMessage m;

    for (;;)
    {
        ssize_t n = msgrcv(qid, &m, sizeof(m) - sizeof(m.type), 0, IPC_NOWAIT);
        if (n == -1)
        {
            if (errno == ENOMSG)
            {
                return 0;
            }
            if (errno == EINTR)
            {
                if (stop_requested)
                {
                    return 0;
                }
                continue;
            }

            perror("scheduler msgrcv");
            return -1;
        }

        if (m.type == MSG_PROCESS)
        {
            if (findProcess(*head, m.id))
            {
                fprintf(stderr,
                        "scheduler: duplicate process id %d ignored\n",
                        m.id);
                continue;
            }

            PCB *p = calloc(1, sizeof(*p));
            if (!p)
            {
                perror("calloc PCB");
                return -1;
            }

            p->id = m.id;
            p->arrival_time = m.arrival;
            p->runtime = m.runtime;
            p->memsize = m.memsize;
            p->memory_start = -1;
            p->executed_at_swap_in = -1;
            p->remaining_time = m.runtime;
            p->original_priority = m.priority;
            p->effective_priority = m.priority;
            p->first_start_time = -1;
            p->last_start_time = -1;
            p->finish_time = -1;
            p->pid = 0;
            p->control_fd = -1;
            p->heap_index = -1;
            p->state = NEW;

            p->aging_priority = m.priority;
            p->ready_since = -1;

            if (*tail)
            {
                (*tail)->next = p;
            }
            else
            {
                *head = p;
            }
            *tail = p;
        }
        else if (m.type == MSG_RESOURCES)
        {
            SchedulerResourceEvent *node = calloc(1, sizeof(*node));
            if (!node)
            {
                perror("calloc resource event");
                return -1;
            }

            node->event.pid = m.id;
            snprintf(node->event.resource_id, sizeof(node->event.resource_id), "%s", m.resource_id);
            node->event.capture_time = m.capture_time;
            node->event.release_time = m.release_time;
            node->next = *resource_head;
            *resource_head = node;
            /* The HPF/resource module consumes these retained events. */
        }
        else if (m.type == MSG_TIME)
        {
            if (m.arrival > *arrival_watermark)
            {
                *arrival_watermark = m.arrival;
            }
        }
        else if (m.type == MSG_END)
        {
            *input_ended = 1;
        }
    }
}

static void accountElapsed(PCB *head, PCB *running, int *last_time, int now, int *quantum_used)
{
    int elapsed = now - *last_time;
    if (elapsed <= 0)
    {
        return;
    }

    for (PCB *p = head; p; p = p->next)
    {
        if (p == running && p->state == RUNNING)
        {
            int used = elapsed < p->remaining_time ? elapsed : p->remaining_time;
            p->executed_time += used;
            p->remaining_time -= used;
            *quantum_used += used;
        }
        else if (p->state == READY || p->state == SWAPPED)
        {
            p->waiting_time += elapsed;
        }
    }

    *last_time = now;
}

static int reapFinished(PCB *head, PCB **running, int now,
                        MemoryManager *memory, SchedulingAlgorithm algorithm,
                        int *memory_freed, MemoryPolicy policy)
{
    for (PCB *p = head; p; p = p->next)
    {
        if (p->pid <= 0 || p->state == FINISHED)
        {
            continue;
        }

        int status;
        pid_t result = waitpid(p->pid, &status, WNOHANG);
        if (result == p->pid)
        {
            if (p->remaining_time > 0)
            {
                fprintf(stderr,
                        "scheduler: process %d exited before its runtime elapsed\n",
                        p->id);
                return -1;
            }
            p->pid = 0;
        }
        else if (result == -1 && errno != EINTR && errno != ECHILD)
        {
            perror("scheduler waitpid");
            return -1;
        }

        if (p->state != FINISHED && p->remaining_time <= 0)
        {
            if (finishProcess(p) == -1)
            {
                perror("finishProcess");
                return -1;
            }
            p->finish_time = now;
            loggerLogFinished(now, p);

            if (algorithm == SCHED_RR && p->memory_allocated)
            {
                if (memoryFree(memory, policy, p->memory_start,
                               p->memory_block_size) == -1)
                {
                    perror("memoryFree");
                    return -1;
                }
                if (memoryRecordFree(memory, p->memsize,
                                     p->memory_block_size) == -1)
                {
                    perror("memoryRecordFree");
                    return -1;
                }
                if (memoryLogFree(now, p->memsize, p->id, p->memory_start,
                                  p->memory_block_size) == -1)
                {
                    perror("memory.log");
                    return -1;
                }
                p->memory_allocated = 0;
                *memory_freed = 1;
            }

            if (*running == p)
            {
                *running = NULL;
            }
        }
    }

    return 0;
}

static int hasReadyProcess(PCB *head, PCB *running)
{
    for (PCB *p = head; p; p = p->next)
    {
        if (p != running && p->state == READY)
        {
            return 1;
        }
    }
    return 0;
}

static int allFinished(PCB *head)
{
    if (!head)
    {
        return 0;
    }

    for (PCB *p = head; p; p = p->next)
    {
        if (p->state != FINISHED)
        {
            return 0;
        }
    }

    return 1;
}
////phase2///

static int enqueueMemoryWait(MemoryWaitNode **head, MemoryWaitNode **tail,
                             PCB *process)
{
    MemoryWaitNode *node = malloc(sizeof(*node));
    if (node == NULL)
    {
        return -1;
    }
    node->process = process;
    node->next = NULL;

    if (*tail != NULL)
    {
        (*tail)->next = node;
    }
    else
    {
        *head = node;
    }
    *tail = node;

    process->memory_waiting = 1;
    process->state = WAITING_MEMORY;
    return 0;
}

/* qsort helper: order allocated PCBs by their current start address. */
static int compareByMemoryStart(const void *a, const void *b)
{
    const PCB *x = *(PCB *const *)a;
    const PCB *y = *(PCB *const *)b;
    return (x->memory_start > y->memory_start) -
           (x->memory_start < y->memory_start);
}

/*
 * Compaction bonus: slide every allocated block towards address 0 (keeping
 * their relative order) so all free bytes become one hole at the end.
 * Moving memory takes no simulated CPU time. Every moved process gets its new
 * addresses, so a later free uses the right range.
 */
static int compactMemory(MemoryManager *memory, int now)
{
    PCB *processes = process_list_head != NULL ? *process_list_head : NULL;

    int count = 0;
    int used = 0;
    for (PCB *p = processes; p != NULL; p = p->next)
    {
        if (p->memory_allocated)
        {
            count++;
            used += p->memory_block_size;
        }
    }
    if (count == 0)
    {
        return 0;
    }

    PCB **blocks = malloc((size_t)count * sizeof(*blocks));
    if (blocks == NULL)
    {
        return -1;
    }
    int i = 0;
    for (PCB *p = processes; p != NULL; p = p->next)
    {
        if (p->memory_allocated)
        {
            blocks[i++] = p;
        }
    }
    qsort(blocks, (size_t)count, sizeof(*blocks), compareByMemoryStart);

    /* Rebuild the hole list first: if it fails, nothing has been moved yet. */
    if (memoryCompactHoles(memory, used) == -1)
    {
        free(blocks);
        return -1;
    }

    int cursor = 0;
    for (i = 0; i < count; i++)
    {
        PCB *p = blocks[i];
        if (p->memory_start != cursor)
        {
            int old_start = p->memory_start;
            int old_end = p->memory_end;
            p->memory_start = cursor;
            p->memory_end = cursor + p->memory_block_size - 1;
            if (compaction_log != NULL)
            {
                fprintf(compaction_log,
                        "At time %d moved process %d from %d-%d to %d-%d\n",
                        now, p->id, old_start, old_end,
                        p->memory_start, p->memory_end);
                fflush(compaction_log);
            }
        }
        cursor += p->memory_block_size;
    }

    free(blocks);
    return 0;
}

static int allocateForProcess(MemoryManager *memory, MemoryPolicy policy,
                              PCB *process, int now)
{
    int start;
    int allocated_size;
    int result = memoryAllocate(memory, policy, process->memsize,
                                &start, &allocated_size);

    /* No single hole fits, but enough bytes are free in total: compact and retry. */
    if (result == 1 &&
        (memory->bonus_mode & MEMORY_BONUS_COMPACTION) &&
        policy != MEMORY_POLICY_BUDDY &&
        memoryTotalFree(memory, policy) >= process->memsize)
    {
        if (compactMemory(memory, now) == -1)
        {
            return -1;
        }
        result = memoryAllocate(memory, policy, process->memsize,
                                &start, &allocated_size);
    }
    if (result != 0)
    {
        return result;
    }

    if (memoryRecordAllocation(memory, process->memsize,
                               allocated_size) == -1)
    {
        memoryFree(memory, policy, start, allocated_size);
        return -1;
    }
    if (memoryLogAllocation(now, process->memsize, process->id,
                            start, allocated_size) == -1)
    {
        int saved_errno = errno;
        memoryRecordFree(memory, process->memsize, allocated_size);
        memoryFree(memory, policy, start, allocated_size);
        errno = saved_errno;
        return -1;
    }

    process->memory_start = start;
    process->memory_end = start + allocated_size - 1;
    process->memory_block_size = allocated_size;
    process->memory_allocated = 1;
    return 0;
}

static void admitToReady(PCB *process, SchedulingAlgorithm algorithm, int now)
{
    if (now > process->arrival_time)
    {
        process->waiting_time += now - process->arrival_time;
    }
    process->memory_waiting = 0;
    process->state = READY;
    if (algorithm == SCHED_HPF_AGING)
    {
        process->ready_since = now;
    }
    processArrived(process, algorithm);
    process->policy_registered = 1;
}

static int admitMemoryWaiters(MemoryManager *memory, MemoryPolicy policy,
                              MemoryWaitNode **head, MemoryWaitNode **tail,
                              SchedulingAlgorithm algorithm, int now)
{
    MemoryWaitNode *previous = NULL;
    MemoryWaitNode *node = *head;

    while (node != NULL)
    {
        MemoryWaitNode *next = node->next;
        PCB *process = node->process;
        int result = allocateForProcess(memory, policy, process, now);
        if (result == -1)
        {
            return -1;
        }
        if (result == 1)
        {
            previous = node;
            node = next;
            continue;
        }

        if (previous != NULL)
        {
            previous->next = next;
        }
        else
        {
            *head = next;
        }
        if (*tail == node)
        {
            *tail = previous;
        }

        free(node);
        admitToReady(process, algorithm, now);
        node = next;
    }

    return 0;
}

static void freeMemoryWaiters(MemoryWaitNode *head)
{
    while (head != NULL)
    {
        MemoryWaitNode *next = head->next;
        free(head);
        head = next;
    }
}

// Swapingggg

static int trySwapOut(MemoryManager *memory, MemoryPolicy policy, PCB *processes,
                      PCB *running, MemoryWaitNode **wait_head, MemoryWaitNode **wait_tail, MemoryWaitNode **swapped_head, MemoryWaitNode **swapped_tail, SchedulingAlgorithm algorithm, int now)
{
    // Nobody is waiting for memory
    if (*wait_head == NULL)
        return 0;

    PCB *waiter = (*wait_head)->process;

    // The first waiter has not waited long enough yet
    if (now - waiter->arrival_time < SWAP_WAIT_THRESHOLD)
        return 0;

    // Block size the waiter really needs (Buddy rounds up to a power of 2)
    int needed = waiter->memsize;
    if (policy == MEMORY_POLICY_BUDDY)
    {
        int size = 1;
        while (size < needed)
            size *= 2;
        needed = size;
    }

    // Choose the victim: the allowed process with the most remaining time
    PCB *victim = NULL;
    for (PCB *p = processes; p != NULL; p = p->next)
    {
        if (p->state != READY || p == running)
            continue; // only processes waiting in the ready queue
        if (!p->memory_allocated)
            continue;
        if (p->executed_at_swap_in == p->executed_time)
            continue; // swapped in and has not run yet: protected
        if (p->remaining_time <= waiter->runtime)
            continue; // only a longer job gives way to a shorter one
        if (p->memory_block_size < needed)
            continue; // freeing it would not be enough for the waiter

        if (victim == NULL ||
            p->remaining_time > victim->remaining_time ||
            (p->remaining_time == victim->remaining_time && p->id > victim->id))
        {
            victim = p;
        }
    }

    if (victim == NULL)
        return 0;

    // Prepare the swapped-queue node first, so a malloc failure changes nothing
    MemoryWaitNode *node = malloc(sizeof(*node));
    if (node == NULL)
        return -1;

    // Save the old addresses for swap.log
    int old_start = victim->memory_start;
    int old_end = victim->memory_end;

    // Free the victim's memory (writes the "freed" line in memory.log)
    if (memoryFree(memory, policy, victim->memory_start,
                   victim->memory_block_size) == -1 ||
        memoryRecordFree(memory, victim->memsize,
                         victim->memory_block_size) == -1 ||
        memoryLogFree(now, victim->memsize, victim->id, victim->memory_start,
                      victim->memory_block_size) == -1)
    {
        free(node);
        return -1;
    }

    victim->memory_allocated = 0;
    victim->memory_start = -1;
    victim->memory_end = -1;
    victim->memory_block_size = 0;

    // Take the victim out of the RR ready queue and put it in the swapped queue
    processDispatched(victim, algorithm);
    victim->state = SWAPPED;

    node->process = victim;
    node->next = NULL;
    if (*swapped_tail == NULL)
        *swapped_head = node;
    else
        (*swapped_tail)->next = node;
    *swapped_tail = node;

    // Give the freed memory to the waiter (writes the "allocated" line)
    if (allocateForProcess(memory, policy, waiter, now) != 0)
        return -1; // cannot happen: the victim's block was big enough

    // Only now remove the waiter from the memory wait queue
    MemoryWaitNode *first = *wait_head;
    *wait_head = first->next;
    if (*wait_head == NULL)
        *wait_tail = NULL;
    free(first);

    admitToReady(waiter, algorithm, now);

    // Use any memory left over from the victim's block for the other waiters
    if (admitMemoryWaiters(memory, policy, wait_head, wait_tail, algorithm, now) == -1)
        return -1;

    if (swap_log != NULL)
    {
        fprintf(swap_log,
                "At time %d swapped out process %d from %d to %d for process %d\n",
                now, victim->id, old_start, old_end, waiter->id);
        fflush(swap_log);
    }
    return 1;
}

static int trySwapIn(MemoryManager *memory, MemoryPolicy policy, MemoryWaitNode **swapped_head, MemoryWaitNode **swapped_tail,
                     SchedulingAlgorithm algorithm, int now)
{
    MemoryWaitNode *previous = NULL;
    MemoryWaitNode *node = *swapped_head;

    while (node != NULL)
    {
        MemoryWaitNode *next = node->next;
        PCB *p = node->process;

        int result = allocateForProcess(memory, policy, p, now);
        if (result == -1)
            return -1;

        if (result == 1)
        {
            // Does not fit yet: keep its place
            previous = node;
            node = next;
            continue;
        }

        // It fits: remove it from the swapped queue
        if (previous == NULL)
            *swapped_head = next;
        else
            previous->next = next;
        if (*swapped_tail == node)
            *swapped_tail = previous;
        free(node);

        // Back to the ready queue, protected until it runs again
        p->state = READY;
        p->executed_at_swap_in = p->executed_time;
        processArrived(p, algorithm);

        if (swap_log != NULL)
        {
            fprintf(swap_log,
                    "At time %d swapped in process %d from %d to %d\n",
                    now, p->id, p->memory_start, p->memory_end);
            fflush(swap_log);
        }

        node = next;
    }
    return 0;
}

////phase2////
static void terminateChildren(PCB *head)
{
    for (PCB *p = head; p; p = p->next)
    {
        if (p->pid > 0)
        {
            kill(p->pid, SIGTERM);
            while (waitpid(p->pid, NULL, 0) == -1 && errno == EINTR)
            {
            }
            p->pid = 0;
        }
        if (p->control_fd >= 0)
        {
            close(p->control_fd);
            p->control_fd = -1;
        }
    }
}

static void freeData(PCB *head, SchedulerResourceEvent *resources)
{
    while (head)
    {
        PCB *next = head->next;
        free(head);
        head = next;
    }

    while (resources)
    {
        SchedulerResourceEvent *next = resources->next;
        free(resources);
        resources = next;
    }
}

static int higherPriorityArrivedNow(PCB *processes, PCB *running, int now)
{
    for (PCB *p = processes; p != NULL; p = p->next)
    {
        if (p->state == READY &&
            p->arrival_time == now &&
            p->effective_priority < running->effective_priority)
        {
            return 1;
        }
    }

    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 6)
    {
        fprintf(stderr,
                "usage: scheduler algorithm quantum context_switch_time memory_policy bonus_mode\n");
        return 2;
    }

    char *end;
    long algorithm_arg = strtol(argv[1], &end, 10);
    if (*end || algorithm_arg < SCHED_SJF || algorithm_arg > SCHED_HPF_AGING)
    {
        fprintf(stderr, "scheduler: invalid algorithm\n");
        return 2;
    }
    SchedulingAlgorithm algorithm = (SchedulingAlgorithm)algorithm_arg;

    long quantum_arg = strtol(argv[2], &end, 10);
    if (*end || quantum_arg < 0 || quantum_arg > INT_MAX ||
        (algorithm == SCHED_RR && quantum_arg == 0))
    {
        fprintf(stderr, "scheduler: invalid quantum\n");
        return 2;
    }
    int quantum = (int)quantum_arg;

    long context_arg = strtol(argv[3], &end, 10);
    if (*end || context_arg < 0 || context_arg > INT_MAX)
    {
        fprintf(stderr, "scheduler: invalid context-switch time\n");
        return 2;
    }
    int context_switch = (int)context_arg;

    long memory_policy_arg = strtol(argv[4], &end, 10);
    if (*end || memory_policy_arg < MEMORY_POLICY_NONE ||
        memory_policy_arg > MEMORY_POLICY_BEST_FIT ||
        (algorithm == SCHED_RR &&
         (memory_policy_arg < MEMORY_POLICY_WORST_FIT ||
          memory_policy_arg > MEMORY_POLICY_BUDDY)) ||
        (algorithm != SCHED_RR && memory_policy_arg != MEMORY_POLICY_NONE))
    {
        fprintf(stderr, "scheduler: invalid memory policy\n");
        return 2;
    }
    MemoryPolicy memory_policy = (MemoryPolicy)memory_policy_arg;

    long bonus_mode_arg = strtol(argv[5], &end, 10);
    if (*end || bonus_mode_arg < MEMORY_BONUS_NONE ||
        bonus_mode_arg > MEMORY_BONUS_BOTH ||
        (algorithm != SCHED_RR && bonus_mode_arg != MEMORY_BONUS_NONE))
    {
        fprintf(stderr, "scheduler: invalid memory bonus mode\n");
        return 2;
    }
    MemoryBonusMode bonus_mode = (MemoryBonusMode)bonus_mode_arg;

    struct sigaction sa;
    sa.sa_handler = requestStop;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int qid = msgget(SCHEDULER_QUEUE_KEY, 0666);
    if (qid == -1)
    {
        perror("scheduler msgget");
        return 1;
    }

    MemoryManager memory = {0};
    if (memoryInit(&memory) == -1)
    {
        perror("memoryInit");
        return 1;
    }
    memory.bonus_mode = bonus_mode;

    initClk();
    if (loggerInit("scheduler.log") == -1)
    {
        memoryDestroy(&memory);
        destroyClk(false);
        return 1;
    }
    if (memoryLogInit(algorithm == SCHED_RR) == -1)
    {
        perror("memory.log");
        loggerClose();
        memoryDestroy(&memory);
        destroyClk(false);
        return 1;
    }

    PCB *processes = NULL;
    PCB *tail = NULL;
    PCB *running = NULL;
    process_list_head = &processes;
    SchedulerResourceEvent *resources = NULL;
    MemoryWaitNode *memory_wait_head = NULL;
    MemoryWaitNode *memory_wait_tail = NULL;

    // for swapping
    MemoryWaitNode *swapped_head = NULL;
    MemoryWaitNode *swapped_tail = NULL;
    int last_swap_check = -1;
    if (bonus_mode == MEMORY_BONUS_SWAPPING)
    {
        swap_log = fopen("swap.log", "w");
    }

    if (algorithm == SCHED_RR && (bonus_mode & MEMORY_BONUS_COMPACTION))
    {
        compaction_log = fopen("compaction.log", "w");
    }

    int input_ended = 0;
    int arrival_watermark = -1;
    int quantum_used = 0;
    int last_time = getClk();
    int switching_until = -1;
    PCB *switch_target = NULL;
    int switch_pending = 0;
    int warned_no_policy = 0;
    int fatal_error = 0;

    while (!stop_requested)
    {
        int now = getClk();
        int memory_freed = 0;
        accountElapsed(processes, running, &last_time, now, &quantum_used);

        if (receiveMessages(qid,
                            &processes,
                            &tail,
                            &resources,
                            &input_ended,
                            &arrival_watermark,
                            algorithm) == -1)
        {
            break;
        }

        handleResourceEvents(running, processes, resources, now, algorithm);
        for (PCB *p = processes; p; p = p->next)
        {
            if (p->needs_ready_queue_update)
            {
                if (algorithm == SCHED_HPF_AGING)
                {
                    p->ready_since = now;
                }
                processUnblocked(p, algorithm);
                p->needs_ready_queue_update = 0;
            }
        }
        if (running && running->state != RUNNING)
        {
            if (running->state != FINISHED)
            {
                loggerLogStopped(now, running);
            }
            running = NULL;
            quantum_used = 0;
            switch_pending = 1;
        }

        PCB *running_before_reap = running;
        if (reapFinished(processes, &running, now, &memory, algorithm,
                         &memory_freed, memory_policy) == -1)
        {
            fatal_error = 1;
            break;
        }
        if (running_before_reap && !running)
        {
            quantum_used = 0;
            switch_pending = 1;
        }

        // Swapping bonus
        if (bonus_mode == MEMORY_BONUS_SWAPPING && memory_freed &&
            trySwapIn(&memory, memory_policy, &swapped_head, &swapped_tail,
                      algorithm, now) == -1)
        {
            perror("trySwapIn");
            fatal_error = 1;
            break;
        }

        /* Finish and free first; then scan memory waiters before new arrivals. */
        if (algorithm == SCHED_RR && memory_freed &&
            admitMemoryWaiters(&memory, memory_policy,
                               &memory_wait_head, &memory_wait_tail,
                               algorithm, now) == -1)
        {
            perror("admitMemoryWaiters");
            fatal_error = 1;
            break;
        }

        /* Wait until every arrival for this second is available before ordering them. */
        if (!input_ended && arrival_watermark < now)
        {
            usleep(1000);
            continue;
        }

        for (PCB *p = processes; p; p = p->next)
        {
            if (!p->policy_registered && !p->memory_waiting &&
                p->arrival_time <= now)
            {
                if (algorithm == SCHED_RR)
                {
                    int result = allocateForProcess(&memory, memory_policy, p, now);
                    if (result == -1)
                    {
                        perror("memory allocation");
                        fatal_error = 1;
                        break;
                    }
                    if (result == 1)
                    {
                        if (enqueueMemoryWait(&memory_wait_head,
                                              &memory_wait_tail, p) == -1)
                        {
                            perror("memory wait queue");
                            fatal_error = 1;
                            break;
                        }
                        continue;
                    }
                }
                admitToReady(p, algorithm, now);
            }
        }
        if (fatal_error)
        {
            break;
        }

        /* Swapping bonus: at most one swap-out check per second, after all memory events. */
        if (bonus_mode == MEMORY_BONUS_SWAPPING && now != last_swap_check)
        {
            last_swap_check = now;
            if (trySwapOut(&memory, memory_policy, processes, running,
                           &memory_wait_head, &memory_wait_tail,
                           &swapped_head, &swapped_tail, algorithm, now) == -1)
            {
                perror("trySwapOut");
                fatal_error = 1;
                break;
            }
        }

        updatePolicyPriorities(processes, now, algorithm);

        if (running)
        {
            int rr_quantum_expired = algorithm == SCHED_RR &&
                                     quantum_used >= quantum;
            int rr_queue_empty = rr_quantum_expired &&
                                 !hasReadyProcess(processes, running);

            if (!rr_queue_empty &&
                !(algorithm == SCHED_HPF_AGING &&
                  now == running->last_start_time) &&
                shouldPreempt(running, processes, algorithm, now,
                              quantum, quantum_used))
            {
                PCB *stopped = running;
                if (stopProcess(stopped) == -1)
                {
                    perror("stopProcess");
                    break;
                }
                loggerLogStopped(now, stopped);
                if (algorithm == SCHED_HPF_AGING)
                {
                    stopped->ready_since = now;
                }
                processPreempted(stopped, algorithm);
                running = NULL;
                quantum_used = 0;
                switch_pending = 0;
                switching_until = context_switch ? now + context_switch : now;
                if (algorithm == SCHED_HPF || algorithm == SCHED_HPF_AGING)
                {
                    switch_target = selectNextProcess(
                        processes, algorithm, now, quantum);
                }
            }
            else if (rr_quantum_expired)
            {
                quantum_used %= quantum;
            }
        }

        if (!running && (switching_until < 0 || now >= switching_until))
        {
            PCB *next = switch_target;
            if (next == NULL || next->state != READY || next->remaining_time <= 0)
            {
                next = selectNextProcess(processes, algorithm, now, quantum);
            }
            if (next)
            {
                if (next->state != READY || next->remaining_time <= 0)
                {
                    fprintf(stderr,
                            "scheduler policy returned a non-ready process\n");
                    break;
                }

                if (switch_pending && context_switch > 0 && switching_until < 0)
                {
                    switching_until = now + context_switch;
                    if (algorithm == SCHED_HPF || algorithm == SCHED_HPF_AGING)
                    {
                        switch_target = next;
                    }
                    switch_pending = 0;
                }
                else
                {
                    if (next->pid == 0)
                    {
                        if (startProcess(next, now) == -1)
                        {
                            perror("startProcess");
                            break;
                        }
                        if (next->first_start_time < 0)
                        {
                            next->first_start_time = now;
                        }
                        loggerLogStarted(now, next);
                    }
                    else
                    {
                        if (resumeProcess(next, now) == -1)
                        {
                            perror("resumeProcess");
                            break;
                        }
                        loggerLogResumed(now, next);
                    }

                    next->last_start_time = now;
                    next->state = RUNNING;
                    processDispatched(next, algorithm);
                    running = next;
                    quantum_used = 0;
                    switch_pending = 0;
                    switch_target = NULL;
                    switching_until = -1;
                    last_time = now;

                    if ((algorithm == SCHED_HPF || algorithm == SCHED_HPF_AGING) &&
                        !(algorithm == SCHED_HPF_AGING &&
                          now == running->last_start_time &&
                          !higherPriorityArrivedNow(processes, running, now)) &&
                        shouldPreempt(running, processes, algorithm,
                                      now, quantum, quantum_used))
                    {
                        PCB *stopped = running;
                        if (stopProcess(stopped) == -1)
                        {
                            perror("stopProcess after context switch");
                            break;
                        }
                        loggerLogStopped(now, stopped);
                        if (algorithm == SCHED_HPF_AGING)
                        {
                            stopped->ready_since = now;
                        }
                        processPreempted(stopped, algorithm);
                        running = NULL;
                        quantum_used = 0;
                        switching_until = context_switch ? now + context_switch : now;
                        switch_target = selectNextProcess(
                            processes, algorithm, now, quantum);
                    }
                }
            }
            else
            {
                if (switching_until >= 0 && now >= switching_until)
                {
                    switching_until = -1;
                    switch_target = NULL;
                }
                if (switching_until < 0)
                {
                    switch_pending = 0;
                }

                if (input_ended && allFinished(processes))
                {
                    if (loggerWritePerf("scheduler.perf", processes) == -1)
                    {
                        fatal_error = 1;
                        break;
                    }
                    if (memory_wait_head != NULL || swapped_head != NULL ||
                        (algorithm == SCHED_RR &&
                         !memoryIsFullyFree(&memory, memory_policy)))
                    {
                        fprintf(stderr,
                                "scheduler: finished with processes waiting or memory not fully free\n");
                        fatal_error = 1;
                        break;
                    }
                    break;
                }
                if (input_ended && algorithm == SCHED_RR &&
                    memory_wait_head != NULL)
                {
                    usleep(1000);
                    continue;
                }
                if (input_ended && !warned_no_policy)
                {
                    fprintf(stderr,
                            "scheduler: no scheduling policy selected a READY "
                            "process; link the SJF/RR/HPF policy hooks\n");
                    warned_no_policy = 1;
                    fatal_error = 1;
                    break;
                }
            }
        }

        usleep(1000);
    }

    loggerClose();
    memoryLogClose();
    policyCleanup(algorithm);
    terminateChildren(processes);
    destroyClk(false);
    freeData(processes, resources);
    freeMemoryWaiters(memory_wait_head);
    freeMemoryWaiters(swapped_head);
    if (swap_log != NULL)
    {
        fclose(swap_log);
    }
    if (compaction_log != NULL)
    {
        fclose(compaction_log);
    }
    memoryDestroy(&memory);
    return fatal_error ? 1 : (stop_requested ? 130 : 0);
}