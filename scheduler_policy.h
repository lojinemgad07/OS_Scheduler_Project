#ifndef SCHEDULER_POLICY_H
#define SCHEDULER_POLICY_H

#include "process.h"

typedef enum
{
    SCHED_SJF = 1,
    SCHED_RR = 2,
    SCHED_HPF = 3,
    SCHED_HPF_AGING = 4
} SchedulingAlgorithm;

typedef struct SchedulerResourceEvent
{
    ResourceEvent event;
    int capture_handled;
    int release_handled;
    struct SchedulerResourceEvent *next;
} SchedulerResourceEvent;


void processArrived(PCB *process, SchedulingAlgorithm algorithm);
PCB *selectNextProcess(PCB *processes, SchedulingAlgorithm algorithm, int now, int quantum);
void processDispatched(PCB *process, SchedulingAlgorithm algorithm);
int shouldPreempt(PCB *running, PCB *processes, SchedulingAlgorithm algorithm, int now, int quantum, int quantum_used);
void processPreempted(PCB *process, SchedulingAlgorithm algorithm);
void processUnblocked(PCB *process, SchedulingAlgorithm algorithm);
void handleResourceEvents(PCB *running, PCB *processes, SchedulerResourceEvent *events, int now, SchedulingAlgorithm algorithm);
void updatePolicyPriorities(PCB *processes,int now, SchedulingAlgorithm algorithm);
void policyCleanup(SchedulingAlgorithm algorithm);

#endif

