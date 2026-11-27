
#ifndef HPF_H
#define HPF_H

#include "scheduler_policy.h"

void hpfArrived(PCB *process);

PCB *hpfSelectNext(PCB *processes, int now);

void hpfDispatched(PCB *process);

int hpfShouldPreempt(PCB *running, PCB *processes, int now);

void hpfPreempted(PCB *process);

void hpfUnblocked(PCB *process);

void hpfHandleResourceEvents(PCB *running, PCB *processes, SchedulerResourceEvent *events, int now);

void hpfUpdatePriority(PCB *process, int newPriority);

void hpfCleanup(void);

#endif
