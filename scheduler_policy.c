#include "scheduler_policy.h"
#include "sjf.h"
#include "rr.h"

#include <stddef.h>

/* Member 3 will provide strong HPF definitions in hpf.c */
__attribute__((weak)) void hpfArrived(PCB *process) { (void)process; }
__attribute__((weak)) PCB *hpfSelectNext(PCB *processes, int now)
{
    (void)processes;
    (void)now;
    return NULL;
}
__attribute__((weak)) void hpfDispatched(PCB *process) { (void)process; }
__attribute__((weak)) int hpfShouldPreempt(PCB *running, PCB *processes, int now)
{
    (void)running;
    (void)processes;
    (void)now;
    return 0;
}
__attribute__((weak)) void hpfPreempted(PCB *process) { (void)process; }
__attribute__((weak)) void hpfUnblocked(PCB *process) { (void)process; }
__attribute__((weak)) void hpfHandleResourceEvents(PCB *processes, SchedulerResourceEvent *events, int now)
{
    (void)processes;
    (void)events;
    (void)now;
}
__attribute__((weak)) void hpfCleanup(void) {}

void processArrived(PCB *process, SchedulingAlgorithm algorithm)
{
    switch (algorithm)
    {
    case SCHED_SJF:
        sjfArrived(process);
        break;
    case SCHED_RR:
        rrArrived(process);
        break;
    case SCHED_HPF:
        hpfArrived(process);
        break;
    }
}

PCB *selectNextProcess(PCB *processes, SchedulingAlgorithm algorithm, int now, int quantum)
{
    (void)quantum;
    switch (algorithm)
    {
    case SCHED_SJF:
        return sjfSelectNext();
    case SCHED_RR:
        return rrSelectNext();
    case SCHED_HPF:
        return hpfSelectNext(processes, now);
    }
    return NULL;
}

void processDispatched(PCB *process, SchedulingAlgorithm algorithm)
{
    switch (algorithm)
    {
    case SCHED_SJF:
        sjfDispatched(process);
        break;
    case SCHED_RR:
        rrDispatched(process);
        break;
    case SCHED_HPF:
        hpfDispatched(process);
        break;
    }
}

int shouldPreempt(PCB *running, PCB *processes, SchedulingAlgorithm algorithm, int now, int quantum, int quantum_used)
{
    switch (algorithm)
    {
    case SCHED_SJF:
        return 0; /* Non-preemptive */
    case SCHED_RR:
        return rrShouldPreempt(running, quantum, quantum_used);
    case SCHED_HPF:
        return hpfShouldPreempt(running, processes, now);
    }
    return 0;
}

void processPreempted(PCB *process, SchedulingAlgorithm algorithm)
{
    switch (algorithm)
    {
    case SCHED_SJF:
        break;
    case SCHED_RR:
        rrPreempted(process);
        break;
    case SCHED_HPF:
        hpfPreempted(process);
        break;
    }
}

void processUnblocked(PCB *process, SchedulingAlgorithm algorithm)
{
    if (algorithm == SCHED_HPF)
    {
        hpfUnblocked(process);
    }
}

void handleResourceEvents(PCB *processes, SchedulerResourceEvent *events, int now, SchedulingAlgorithm algorithm)
{
    if (algorithm == SCHED_HPF)
    {
        hpfHandleResourceEvents(processes, events, now);
    }
}

void policyCleanup(SchedulingAlgorithm algorithm)
{
    switch (algorithm)
    {
    case SCHED_SJF:
        sjfCleanup();
        break;
    case SCHED_RR:
        rrCleanup();
        break;
    case SCHED_HPF:
        hpfCleanup();
        break;
    }
}