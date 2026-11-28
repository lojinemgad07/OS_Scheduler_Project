#ifndef PROCESS_CONTROL_H
#define PROCESS_CONTROL_H

#include "process.h"

int startProcess(PCB *process, int start_time);

int stopProcess(PCB *process);

int resumeProcess(PCB *process, int now);

int blockProcess(PCB *process);

int unblockProcess(PCB *process);

int finishProcess(PCB *process);

#endif
