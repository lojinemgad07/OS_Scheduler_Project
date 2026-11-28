#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "process.h"

typedef struct
{
    int remaining_time;
    int clock_time;
} ProcessSync;

static int sendProcessSync(PCB *process, int remaining_time, int clock_time)
{
    if (process == NULL || process->control_fd < 0)
    {
        errno = EINVAL;
        return -1;
    }

    ProcessSync sync = {remaining_time, clock_time};
    const char *data = (const char *)&sync;
    size_t remaining = sizeof(sync);
    while (remaining > 0)
    {
        ssize_t written = write(process->control_fd, data, remaining);
        if (written == -1)
        {
            if (errno == EINTR)
                continue;
            return -1;
        }
        data += written;
        remaining -= (size_t)written;
    }
    return 0;
}

static int signalProcess(PCB *process, int signal_number)
{
    if (process == NULL || process->pid <= 0)
    {
        errno = EINVAL;
        return -1;
    }

    return kill(process->pid, signal_number);
}

int startProcess(PCB *process, int start_time)
{
    if (process == NULL || process->runtime <= 0)
    {
        errno = EINVAL;
        return -1;
    }

    int control_pipe[2];
    if (pipe(control_pipe) == -1)
    {
        return -1;
    }

    pid_t child = fork();
    if (child == -1)
    {
        int saved_errno = errno;
        close(control_pipe[0]);
        close(control_pipe[1]);
        errno = saved_errno;
        return -1;
    }

    if (child == 0)
    {
        close(control_pipe[1]);

        char runtime_arg[32];
        char start_time_arg[32];
        char control_fd_arg[32];
        snprintf(runtime_arg, sizeof(runtime_arg), "%d", process->remaining_time);
        snprintf(start_time_arg, sizeof(start_time_arg), "%d", start_time);
        snprintf(control_fd_arg, sizeof(control_fd_arg), "%d", control_pipe[0]);
        execl("./process.out", "process.out", runtime_arg,
              start_time_arg, control_fd_arg, (char *)NULL);
        perror("exec process.out");
        _exit(127);
    }

    close(control_pipe[0]);
    process->control_fd = control_pipe[1];
    process->pid = child;
    process->state = RUNNING;
    return 0;
}

int stopProcess(PCB *process)
{
    if (signalProcess(process, SIGSTOP) == -1)
    {
        return -1;
    }
    process->state = READY;
    return 0;
}

int resumeProcess(PCB *process, int now)
{
    if (process == NULL || process->control_fd < 0)
    {
        errno = EINVAL;
        return -1;
    }

    if (sendProcessSync(process, process->remaining_time, now) == -1)
    {
        return -1;
    }

    if (signalProcess(process, SIGCONT) == -1)
    {
        return -1;
    }

    process->state = RUNNING;
    return 0;
}

int blockProcess(PCB *process)
{
    if (process == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    if (process->pid > 0 && process->state == RUNNING &&
        signalProcess(process, SIGSTOP) == -1)
    {
        return -1;
    }

    process->state = BLOCKED;
    return 0;
}

int unblockProcess(PCB *process)
{
    if (process == NULL || process->state != BLOCKED)
    {
        errno = EINVAL;
        return -1;
    }

    process->state = READY;
    process->needs_ready_queue_update = 1;
    return 0;
}

int finishProcess(PCB *process)
{
    if (process == NULL)
    {
        errno = EINVAL;
        return -1;
    }

    if (process->pid > 0)
    {
        if (sendProcessSync(process, 0, process->last_start_time) == -1 &&
            errno != EPIPE && errno != EAGAIN)
        {
            return -1;
        }
        if (process->state == BLOCKED &&
            kill(process->pid, SIGCONT) == -1 && errno != ESRCH)
        {
            return -1;
        }

        int status;
        pid_t result;
        do
        {
            result = waitpid(process->pid, &status, 0);
        } while (result == -1 && errno == EINTR);

        if (result == -1 && errno != ECHILD)
        {
            return -1;
        }
        process->pid = 0;
    }

    if (process->control_fd >= 0)
    {
        close(process->control_fd);
        process->control_fd = -1;
    }

    process->state = FINISHED;
    return 0;
}

