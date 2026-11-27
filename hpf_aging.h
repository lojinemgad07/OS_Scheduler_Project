
#ifndef HPF_AGING_H
#define HPF_AGING_H

#include "scheduler_policy.h"

void hpfAgingArrived(PCB *process);

PCB *hpfAgingSelectNext(PCB *processes, int now);

void hpfAgingDispatched(PCB *process);

int hpfAgingShouldPreempt(PCB *running, PCB *processes, int now);

void hpfAgingPreempted(PCB *process);

void hpfAgingUnblocked(PCB *process);

void hpfAgingUpdatePriorities(PCB *processes, int now);

void hpfAgingHandleResourceEvents(
    PCB *running,
    PCB *processes,
    SchedulerResourceEvent *events,
    int now
);

void hpfAgingCleanup(void);

#endif
