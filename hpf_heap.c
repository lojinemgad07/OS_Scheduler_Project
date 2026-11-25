
#include "hpf_heap.h"
#include <stdlib.h>

// Compare two processes by effective priority.
// If priorities are equal, smaller process ID wins.
static int higherPriority(PCB *a, PCB *b)
{
    if (a->effective_priority != b->effective_priority)
        return a->effective_priority < b->effective_priority;

    return a->id < b->id;
}

// Initialize an empty heap
void heapInit(HPFHeap *heap)
{
    heap->arr = NULL;
    heap->size = 0;
    heap->capacity = 0;
}

// Insert a READY process into the heap

int heapInsert(HPFHeap *heap, PCB *p)
{
    // Check that the heap and process are valid
    if (heap == NULL || p == NULL || p->state != READY)
        return -1;

    // Prevent inserting the same process twice
    for (int j = 0; j < heap->size; j++) {
        if (heap->arr[j] == p)
            return -1;
    }

    // Increase capacity if the array is full
    if (heap->size == heap->capacity) {
        int newCapacity = heap->capacity == 0 ? 4 : heap->capacity * 2;

        PCB **temp = realloc(heap->arr,
                             newCapacity * sizeof(PCB *));

        if (temp == NULL)
            return -1;

        heap->arr = temp;
        heap->capacity = newCapacity;
    }

    // Insert the process at the end
    int i = heap->size;
    heap->arr[i] = p;
    heap->size++;

    // Heapify up
    while (i > 0) {
        int parent = (i - 1) / 2;

        if (!higherPriority(heap->arr[i], heap->arr[parent]))
            break;

        PCB *temp = heap->arr[i];
        heap->arr[i] = heap->arr[parent];
        heap->arr[parent] = temp;

        i = parent;
    }

    return 0;
}

// Return highest-priority process without removing it
PCB *heapPeek(HPFHeap *heap)
{
   if (heap == NULL || heap->size == 0)
    return NULL;

    return heap->arr[0];
}

// Remove and return highest-priority process
PCB *heapPop(HPFHeap *heap)
{
    if (heap == NULL || heap->size == 0)
    return NULL;

    PCB *top = heap->arr[0];

    heap->size--;

    if (heap->size == 0)
        return top;

    // Replace root with last element
    heap->arr[0] = heap->arr[heap->size];

    // Heapify down
    int i = 0;

    while (1) {
        int left = 2 * i + 1;
        int right = 2 * i + 2;
        int smallest = i;

        if (left < heap->size &&
            higherPriority(heap->arr[left], heap->arr[smallest])) {
            smallest = left;
        }

        if (right < heap->size &&
            higherPriority(heap->arr[right], heap->arr[smallest])) {
            smallest = right;
        }

        if (smallest == i)
            break;

        PCB *temp = heap->arr[i];
        heap->arr[i] = heap->arr[smallest];
        heap->arr[smallest] = temp;

        i = smallest;
    }

    return top;
}

// Rearrange heap after a process's effective priority changes
void heapUpdatePriority(HPFHeap *heap, PCB *p)
{
    if (heap == NULL || p == NULL)
    return;

    int i = -1;

    // Find the process
    for (int j = 0; j < heap->size; j++) {
        if (heap->arr[j] == p) {
            i = j;
            break;
        }
    }

    // Process is not in the READY heap
    if (i == -1)
        return;

    // Heapify up
    while (i > 0) {
        int parent = (i - 1) / 2;

        if (!higherPriority(heap->arr[i], heap->arr[parent]))
            break;

        PCB *temp = heap->arr[i];
        heap->arr[i] = heap->arr[parent];
        heap->arr[parent] = temp;

        i = parent;
    }

    // Heapify down
    while (1) {
        int left = 2 * i + 1;
        int right = 2 * i + 2;
        int smallest = i;

        if (left < heap->size &&
            higherPriority(heap->arr[left], heap->arr[smallest])) {
            smallest = left;
        }

        if (right < heap->size &&
            higherPriority(heap->arr[right], heap->arr[smallest])) {
            smallest = right;
        }

        if (smallest == i)
            break;

        PCB *temp = heap->arr[i];
        heap->arr[i] = heap->arr[smallest];
        heap->arr[smallest] = temp;

        i = smallest;
    }
}

// Free heap array memory
void heapFree(HPFHeap *heap)
{
    free(heap->arr);
    heap->arr = NULL;
    heap->size = 0;
    heap->capacity = 0;
}
