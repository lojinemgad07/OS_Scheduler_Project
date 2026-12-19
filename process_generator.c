#include "headers.h"
#include "process.h"
#include "ipc.h"

#include <errno.h>
#include <ctype.h>
#include <string.h>
#include <limits.h>
#include <sys/msg.h>

#define INPUT_LIMIT 100000

typedef struct {
    int pid;
    int capture;
    int release;
    char resource[32];
} ResourceRecord;

static volatile sig_atomic_t interrupted;
static pid_t clock_pid = -1;
static pid_t scheduler_pid = -1;
static int queue_id = -1;

static void onSignal(int sig)
{
    (void)sig;
    interrupted = 1;
}

static int compareProcessId(const void *a, const void *b)
{
    const Process *x = a;
    const Process *y = b;
    return (x->id > y->id) - (x->id < y->id);
}

static int compareProcess(const void *a, const void *b)
{
    const Process *x = a;
    const Process *y = b;

    if (x->arrival != y->arrival) {
        return (x->arrival > y->arrival) - (x->arrival < y->arrival);
    }

    return (x->id > y->id) - (x->id < y->id);
}

static int sendMessage(const SchedulerMessage *message)
{
    while (msgsnd(queue_id, message, sizeof(*message) - sizeof(message->type), 0) == -1) {
        if (errno != EINTR || interrupted) {
            return -1;
        }
    }

    return 0;
}

static int loadProcesses(const char *path, Process **out, size_t *count)
{
    FILE *file = fopen(path, "r");
    if (!file) {
        perror(path);
        return -1;
    }

    Process *items = NULL;
    size_t used = 0;
    size_t capacity = 0;
    char line[256];
    int line_number = 0;

    while (fgets(line, sizeof(line), file)) {
        line_number++;
        if (line[0] == '#' || line[0] == '\n') {
            continue;
        }

        Process process;
        /////Phase 2//////
        int consumed = 0;
        if (sscanf(line, "%d%d%d%d%n", &process.id, &process.arrival,
                   &process.runtime, &process.priority, &consumed) != 4) {
            fprintf(stderr, "%s:%d: expected id, arrival, runtime, priority, and optional memsize\n",
                    path, line_number);
            free(items);
            fclose(file);
            return -1;
        }

        char *memsize_text = line + consumed;
        while (isspace((unsigned char)*memsize_text)) {
            memsize_text++;
        }
        process.memsize = 0;
        if (*memsize_text != '\0') {
            char *end = NULL;
            errno = 0;
            long memsize_value = strtol(memsize_text, &end, 10);
            while (end != NULL && isspace((unsigned char)*end)) {
                end++;
            }
            if (end == memsize_text || errno == ERANGE || *end != '\0' ||
                memsize_value < INT_MIN || memsize_value > INT_MAX) {
                fprintf(stderr, "%s:%d: memsize must be an integer\n",
                        path, line_number);
                free(items);
                fclose(file);
                return -1;
            }
            process.memsize = (int)memsize_value;
        }

        if (process.id < 0 || process.arrival < 1 || process.runtime <= 0 ||
            process.priority < 0 || process.priority > 10) {
            fprintf(stderr,
                    "%s:%d: expected id >= 0, arrival >= 1, runtime > 0, priority in [0, 10]\n",
                    path,
                    line_number);
            free(items);
            fclose(file);
            return -1;
        }

        /////Phase 2//////
        if (used == capacity) {
            capacity = capacity ? capacity * 2 : 16;
            Process *expanded = realloc(items, capacity * sizeof(*items));
            if (!expanded) {
                free(items);
                fclose(file);
                return -1;
            }
            items = expanded;
        }

        items[used++] = process;
        if (used > INPUT_LIMIT) {
            fprintf(stderr, "too many processes\n");
            free(items);
            fclose(file);
            return -1;
        }
    }

    if (ferror(file)) {
        perror(path);
        free(items);
        fclose(file);
        return -1;
    }

    fclose(file);

    qsort(items, used, sizeof(*items), compareProcessId);
    for (size_t i = 1; i < used; ++i) {
        if (items[i - 1].id == items[i].id) {
            fprintf(stderr, "%s: duplicate process id %d\n", path, items[i].id);
            free(items);
            return -1;
        }
    }

    qsort(items, used, sizeof(*items), compareProcess);
    *out = items;
    *count = used;
    return 0;
}

static int loadResources(const char *path, ResourceRecord **out, size_t *count)
{
    FILE *file = fopen(path, "r");
    if (!file && errno == ENOENT) {
        *out = NULL;
        *count = 0;
        return 0;
    }
    if (!file) {
        perror(path);
        return -1;
    }

    ResourceRecord *items = NULL;
    size_t used = 0;
    size_t capacity = 0;
    char line[256];
    int line_number = 0;

    while (fgets(line, sizeof(line), file)) {
        line_number++;
        if (line[0] == '#' || line[0] == '\n') {
            continue;
        }

        ResourceRecord resource;
        if (sscanf(line, "%d%31s%d%d", &resource.pid, resource.resource, &resource.capture, &resource.release) != 4 || resource.capture < 0 || resource.release <= resource.capture) {
            fprintf(stderr, "%s:%d: expected pid resource capture release\n", path, line_number);
            free(items);
            fclose(file);
            return -1;
        }

        if (used == capacity) {
            capacity = capacity ? capacity * 2 : 16;
            ResourceRecord *expanded = realloc(items, capacity * sizeof(*items));
            if (!expanded) {
                free(items);
                fclose(file);
                return -1;
            }
            items = expanded;
        }

        items[used++] = resource;
        if (used > INPUT_LIMIT) {
            fprintf(stderr, "too many resource events\n");
            free(items);
            fclose(file);
            return -1;
        }
    }

    if (ferror(file)) {
        perror(path);
        free(items);
        fclose(file);
        return -1;
    }

    fclose(file);
    *out = items;
    *count = used;
    return 0;
}
/////Phase 2//////

static int parseBonusValue(const char *text, int *mode)
{
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (text == end || errno == ERANGE || *end != '\0' || value < 0 || value > 3) {
        return -1;
    }
    *mode = (int)value;
    return 0;
}

static int parseBonusMode(int argc, char **argv, int *mode, int *explicit_mode)
{
    *mode = 0;
    *explicit_mode = 0;
    const char *environment_value = getenv("OS_SCHEDULER_BONUS");
    if (environment_value != NULL && *environment_value != '\0') {
        if (parseBonusValue(environment_value, mode) == -1) {
            return -1;
        }
        *explicit_mode = 1;
    }

    int command_line_seen = 0;
    for (int i = 1; i < argc; ++i) {
        const char *value = NULL;
        if (strcmp(argv[i], "--bonus") == 0) {
            if (++i >= argc) {
                return -1;
            }
            value = argv[i];
        } else if (strncmp(argv[i], "--bonus=", 8) == 0) {
            value = argv[i] + 8;
        } else {
            return -1;
        }
        if (command_line_seen || parseBonusValue(value, mode) == -1) {
            return -1;
        }
        command_line_seen = 1;
        *explicit_mode = 1;
    }
    return 0;
}

    /////Phase 2//////
static int launch(const char *path, char *const args[])
{
    pid_t child = fork();
    if (child == -1) {
        return -1;
    }

    if (child == 0) {
        execv(path, args);
        perror(path);
        _exit(127);
    }

    return (int)child;
}

static void cleanup(void)
{
    if (scheduler_pid > 0) {
        kill(scheduler_pid, SIGINT);
    }
    if (clock_pid > 0) {
        kill(clock_pid, SIGINT);
    }

    if (scheduler_pid > 0) {
        while (waitpid(scheduler_pid, NULL, 0) == -1 && errno == EINTR) {
        }
    }
    if (clock_pid > 0) {
        while (waitpid(clock_pid, NULL, 0) == -1 && errno == EINTR) {
        }
    }
    if (queue_id >= 0) {
        msgctl(queue_id, IPC_RMID, NULL);
    }
}

int main(int argc, char **argv)
{
    struct sigaction signal_action;
    signal_action.sa_handler = onSignal;
    sigemptyset(&signal_action.sa_mask);
    signal_action.sa_flags = 0;
    sigaction(SIGINT, &signal_action, NULL);
    sigaction(SIGTERM, &signal_action, NULL);

    Process *processes = NULL;
    ResourceRecord *resources = NULL;
    size_t process_count = 0;
    size_t resource_count = 0;
    int algorithm;
    int quantum = 0;
    int context_switch = 0;
    int memory_policy = 0;
    int bonus_mode = 0;
    int bonus_mode_explicit = 0;

    if (loadProcesses("processes.txt", &processes, &process_count) ||
        loadResources("resources.txt", &resources, &resource_count)) {
        goto fail;
    }

    if (!process_count) {
        fprintf(stderr, "processes.txt contains no processes\n");
        goto fail;
    }
    if (parseBonusMode(argc, argv, &bonus_mode, &bonus_mode_explicit) == -1) {
        fprintf(stderr,
                "bonus mode must be 0..3 via --bonus N, --bonus=N, or OS_SCHEDULER_BONUS\n");
        goto fail;
    }

    /* A resource still held at process termination is released at finish. */
    for (size_t i = 0; i < resource_count; ++i) {
        for (size_t j = 0; j < process_count; ++j) {
            if (processes[j].id == resources[i].pid &&
                resources[i].release > processes[j].runtime &&
                resources[i].capture < processes[j].runtime) {
                resources[i].release = processes[j].runtime;
                break;
            }
        }
    }

    printf("Scheduling algorithm: 1) SJF  2) RR  3) HPF  4) HPF with Aging\nChoice: ");    fflush(stdout);
    if (scanf("%d", &algorithm) != 1 || algorithm < 1 || algorithm > 4) {
        fprintf(stderr, "invalid algorithm\n");
        goto fail;
    }

    if (algorithm != 2) {
        bonus_mode = 0;
    }

    if (algorithm == 2) {
        for (size_t i = 0; i < process_count; ++i) {
            if (processes[i].memsize < 1 || processes[i].memsize > 256) {
                fprintf(stderr,
                        "process %d has no valid memsize; RR requires values in [1, 256]\n",
                        processes[i].id);
                goto fail;
            }
        }
    }

    if (algorithm == 2) {
        printf("Round Robin quantum: ");
        if (scanf("%d", &quantum) != 1 || quantum <= 0) {
            fprintf(stderr, "quantum must be positive\n");
            goto fail;
        }
    }

    if (algorithm == 2) {
        printf("Context-switch time: ");
        if (scanf("%d", &context_switch) != 1 || context_switch < 0) {
            fprintf(stderr, "context-switch time must be nonnegative\n");
            goto fail;
        }
    } else {
        context_switch = 1;
        printf("SJF and HPF use a fixed 1-second context switch.\n");
    }

    if (algorithm == 2) {
        printf("Memory policy: 1) Worst Fit  2) Next Fit  3) Buddy\nChoice: ");
        fflush(stdout);
        if (scanf("%d", &memory_policy) != 1 ||
            memory_policy < 1 || memory_policy > 3) {
            fprintf(stderr, "invalid memory policy\n");
            goto fail;
        }

        if (!bonus_mode_explicit) {
            printf("Bonus mode: 0) None  1) Compaction  2) Swapping  3) Both\nChoice (default 0): ");
            fflush(stdout);
            int input_result = scanf("%d", &bonus_mode);
            if (input_result == 1) {
                if (bonus_mode < 0 || bonus_mode > 3) {
                    fprintf(stderr, "invalid bonus mode\n");
                    goto fail;
                }
            } else if (input_result == EOF) {
                clearerr(stdin);
                bonus_mode = 0;
            } else {
                fprintf(stderr, "invalid bonus mode\n");
                goto fail;
            }
        }
    }

    queue_id = msgget(SCHEDULER_QUEUE_KEY, IPC_CREAT | 0666);
    if (queue_id == -1) {
        perror("msgget");
        goto fail;
    }

    char *clock_args[] = {"./clk.out", NULL};
    clock_pid = launch("./clk.out", clock_args);
    if (clock_pid < 0) {
        perror("launch clock");
        goto fail;
    }

    initClk();

    char algorithm_arg[16];
    char quantum_arg[16];
    char context_arg[16];
    char memory_policy_arg[16];
    char bonus_mode_arg[16];
    snprintf(algorithm_arg, sizeof(algorithm_arg), "%d", algorithm);
    snprintf(quantum_arg, sizeof(quantum_arg), "%d", quantum);
    snprintf(context_arg, sizeof(context_arg), "%d", context_switch);
    snprintf(memory_policy_arg, sizeof(memory_policy_arg), "%d", memory_policy);
    snprintf(bonus_mode_arg, sizeof(bonus_mode_arg), "%d", bonus_mode);

    char *scheduler_args[] = {
        "./scheduler.out",
        algorithm_arg,
        quantum_arg,
        context_arg,
        memory_policy_arg,
        bonus_mode_arg,
        NULL
    };
    scheduler_pid = launch("./scheduler.out", scheduler_args);
    if (scheduler_pid < 0) {
        perror("launch scheduler");
        destroyClk(false);
        goto fail;
    }

    for (size_t i = 0; i < resource_count; ++i) {
        SchedulerMessage message = {0};
        message.type = MSG_RESOURCES;
        message.id = resources[i].pid;
        snprintf(message.resource_id, sizeof(message.resource_id), "%s",
                 resources[i].resource);
        message.capture_time = resources[i].capture;
        message.release_time = resources[i].release;

        if (sendMessage(&message)) {
            goto running_fail;
        }
    }

    size_t next_process = 0;
    int announced_time = -1;

    while (next_process < process_count && !interrupted) {
        int now = getClk();

        while (announced_time < now) {
            announced_time++;

            while (next_process < process_count &&
                   processes[next_process].arrival <= announced_time) {
                SchedulerMessage message = {0};
                message.type = MSG_PROCESS;
                message.id = processes[next_process].id;
                message.arrival = processes[next_process].arrival;
                message.runtime = processes[next_process].runtime;
                message.priority = processes[next_process].priority;
                message.memsize = processes[next_process].memsize;

                if (sendMessage(&message)) {
                    goto running_fail;
                }
                next_process++;
            }

            SchedulerMessage time_message = {0};
            time_message.type = MSG_TIME;
            time_message.arrival = announced_time;
            if (sendMessage(&time_message)) {
                goto running_fail;
            }
        }

        if (next_process < process_count) {
            usleep(1000);
        }
    }

    if (interrupted) {
        goto running_fail;
    }

    SchedulerMessage end_message = {0};
    end_message.type = MSG_END;
    if (sendMessage(&end_message)) {
        goto running_fail;
    }

    destroyClk(false);
    int scheduler_status = 0;
    pid_t waited;
    do {
        waited = waitpid(scheduler_pid, &scheduler_status, 0);
    } while (waited == -1 && errno == EINTR);
    scheduler_pid = -1;

    if (waited == -1 || !WIFEXITED(scheduler_status) ||
        WEXITSTATUS(scheduler_status) != 0) {
        fprintf(stderr, "scheduler exited unsuccessfully\n");
        free(processes);
        free(resources);
        cleanup();
        return 1;
    }

    free(processes);
    free(resources);
    cleanup();
    return 0;

running_fail:
    destroyClk(false);
fail:
    free(processes);
    free(resources);
    cleanup();
    return 1;
}

