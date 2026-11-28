#include "hpf_heap.h"
#include <stdlib.h>


static int higherPriority(PCB *a, PCB *b)
{
    if (a->effective_priority != b->effective_priority)
        return a->effective_priority < b->effective_priority;

    return a->id < b->id;
}

static void swap(HPFHeap *heap, int i, int j)
{
    PCB *temp = heap->arr[i];
    heap->arr[i] = heap->arr[j];
    heap->arr[j] = temp;

    heap->arr[i]->heap_index = i;
    heap->arr[j]->heap_index = j;
}

void heapInit(HPFHeap *heap)
{
    if (heap == NULL)
        return;

    heap->arr = NULL;
    heap->size = 0;
    heap->capacity = 0;
}

int heapInsert(HPFHeap *heap, PCB *p)
{
    if (heap == NULL || p == NULL || p->state != READY)
        return -1;

    if (p->heap_index != -1)
        return -1;
//full arr
    if (heap->size == heap->capacity)
    {
        int newCapacity = heap->capacity == 0 ? 4 : heap->capacity * 2;

        PCB **temp = realloc(heap->arr,
                             newCapacity * sizeof(PCB *));

        if (temp == NULL)
            return -1;

        heap->arr = temp;
        heap->capacity = newCapacity;
    }

    int i = heap->size;
    heap->arr[i] = p;
    p->heap_index = i;
    heap->size++;

    //Heapify 
    while (i > 0)
    {
        int parent = (i - 1) / 2;

        if (!higherPriority(heap->arr[i], heap->arr[parent]))
            break;

        swap(heap, i, parent);
        i = parent;
    }

    return 0;
}

PCB *heapPeek(HPFHeap *heap)
{
    if (heap == NULL || heap->size == 0)
        return NULL;

    return heap->arr[0];
}

PCB *heapPop(HPFHeap *heap)
{
    if (heap == NULL || heap->size == 0)
        return NULL;

    PCB *top = heap->arr[0];

    top->heap_index = -1;
    heap->size--;

    if (heap->size == 0)
        return top;

    heap->arr[0] = heap->arr[heap->size];
    heap->arr[0]->heap_index = 0;

    //heapify down
    int i = 0;

    while (1)
    {
        int left = 2 * i + 1;
        int right = 2 * i + 2;
        int smallest = i;

        if (left < heap->size &&
            higherPriority(heap->arr[left], heap->arr[smallest]))
        {
            smallest = left;
        }

        if (right < heap->size &&
            higherPriority(heap->arr[right], heap->arr[smallest]))
        {
            smallest = right;
        }

        if (smallest == i)
            break;

        swap(heap, i, smallest);
        i = smallest;
    }

    return top;
}

int heapRemove(HPFHeap *heap, PCB *process)
{
    if (heap == NULL || process == NULL)
        return -1;

    int index = process->heap_index;
    if (index < 0 || index >= heap->size || heap->arr[index] != process)
        return -1;

    process->heap_index = -1;
    heap->size--;
    if (index == heap->size)
        return 0;

    heap->arr[index] = heap->arr[heap->size];
    heap->arr[index]->heap_index = index;

    while (index > 0)
    {
        int parent = (index - 1) / 2;
        if (!higherPriority(heap->arr[index], heap->arr[parent]))
            break;
        swap(heap, index, parent);
        index = parent;
    }

    while (1)
    {
        int left = 2 * index + 1;
        int right = 2 * index + 2;
        int best = index;

        if (left < heap->size && higherPriority(heap->arr[left], heap->arr[best]))
            best = left;
        if (right < heap->size && higherPriority(heap->arr[right], heap->arr[best]))
            best = right;
        if (best == index)
            break;
        swap(heap, index, best);
        index = best;
    }

    return 0;
}

void heapUpdatePriority(HPFHeap *heap, PCB *p)
{
    if (heap == NULL || p == NULL)
        return;

    int i = p->heap_index;

    if (i < 0 || i >= heap->size || heap->arr[i] != p)
        return;

    while (i > 0)
    {
        int parent = (i - 1) / 2;

        if (!higherPriority(heap->arr[i], heap->arr[parent]))
            break;

        swap(heap, i, parent);
        i = parent;
    }

    while (1)
    {
        int left = 2 * i + 1;
        int right = 2 * i + 2;
        int smallest = i;

        if (left < heap->size &&
            higherPriority(heap->arr[left], heap->arr[smallest]))
        {
            smallest = left;
        }

        if (right < heap->size &&
            higherPriority(heap->arr[right], heap->arr[smallest]))
        {
            smallest = right;
        }

        if (smallest == i)
            break;

        swap(heap, i, smallest);
        i = smallest;
    }
}

void heapFree(HPFHeap *heap)
{
    if (heap == NULL)
        return;

    for (int i = 0; i < heap->size; i++)
    {
        heap->arr[i]->heap_index = -1;
    }

    free(heap->arr);

    heap->arr = NULL;
    heap->size = 0;
    heap->capacity = 0;
}
