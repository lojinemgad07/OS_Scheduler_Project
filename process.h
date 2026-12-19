#ifndef PROCESS_H
#define PROCESS_H

#include <sys/types.h>

typedef enum {
    NEW,
    READY,
    RUNNING,
    BLOCKED,
    FINISHED,
    WAITING_MEMORY,
    SWAPPED
} ProcessState;

typedef struct {
    int id;
    int arrival;
    int runtime;
    int priority;
    int memsize;
} Process;

typedef struct PCB {

    int id;
    int arrival_time;
    int runtime;
    int memsize;
    int memory_start;
    int memory_end;
    int memory_block_size;
    int memory_allocated;
    int memory_waiting;
    int executed_at_swap_in;

    int remaining_time;
    int executed_time;

    int waiting_time;
    int original_priority;
    int effective_priority;

    int aging_priority;
    int ready_since;

    int first_start_time;
    int last_start_time;
    int finish_time;

    pid_t pid;
    int control_fd;

    ProcessState state;
    int policy_registered;
    int needs_ready_queue_update;

    int heap_index;   

    struct PCB *next;

} PCB;

typedef struct {
    int pid;
    char resource_id[32];
    int capture_time;
    int release_time;
} ResourceEvent;

#endif



