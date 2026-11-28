#ifndef HPF_HEAP_H
#define HPF_HEAP_H

#include "process.h"

typedef struct {
    PCB **arr;
    int size;
    int capacity;
} HPFHeap;

void heapInit(HPFHeap *heap);
int heapInsert(HPFHeap *heap, PCB *p);
PCB *heapPeek(HPFHeap *heap);
PCB *heapPop(HPFHeap *heap);
int heapRemove(HPFHeap *heap, PCB *process);
void heapUpdatePriority(HPFHeap *heap, PCB *p);
void heapFree(HPFHeap *heap);

#endif