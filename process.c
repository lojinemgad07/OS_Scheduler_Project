#include "headers.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

struct ProcessSync
{
    int remaining_time;
    int clock_time;
};

static int readSyncUpdates(int fd, int *remaining_time, int *previous_time,
                           int *finish_requested)
{
    static unsigned char buffer[sizeof(struct ProcessSync)];
    static size_t buffered = 0;

    for (;;)
    {
        ssize_t count = read(fd, buffer + buffered, sizeof(buffer) - buffered);
        if (count > 0)
        {
            buffered += (size_t)count;
            if (buffered == sizeof(buffer))
            {
                struct ProcessSync sync;
                memcpy(&sync, buffer, sizeof(sync));
                if (sync.remaining_time < 0)
                {
                    errno = EINVAL;
                    return -1;
                }
                if (sync.remaining_time == 0)
                {
                    *finish_requested = 1;
                }
                else
                {
                    *remaining_time = sync.remaining_time;
                    *previous_time = sync.clock_time;
                }
                buffered = 0;
            }
            continue;
        }

        if (count == -1 && errno == EINTR)
        {
            continue;
        }
        if (count == -1 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            return 0;
        }
        if (count == 0)
        {
            return 0;
        }
        return -1;
    }
}

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        fprintf(stderr, "usage: process.out runtime start_time control_fd\n");
        return 2;
    }

    char *end = NULL;
    long remaining_arg = strtol(argv[1], &end, 10);
    if (!end || *end || remaining_arg < 0 || remaining_arg > INT_MAX)
    {
        fprintf(stderr, "invalid runtime\n");
        return 2;
    }

    end = NULL;
    long start_time_arg = strtol(argv[2], &end, 10);
    if (!end || *end || start_time_arg < 0 || start_time_arg > INT_MAX)
    {
        fprintf(stderr, "invalid start time\n");
        return 2;
    }

    end = NULL;
    long control_fd_arg = strtol(argv[3], &end, 10);
    if (!end || *end || control_fd_arg < 0 || control_fd_arg > INT_MAX)
    {
        fprintf(stderr, "invalid control pipe\n");
        return 2;
    }

    int control_fd = (int)control_fd_arg;
    int flags = fcntl(control_fd, F_GETFL);
    if (flags == -1 || fcntl(control_fd, F_SETFL, flags | O_NONBLOCK) == -1)
    {
        perror("process control pipe");
        return 1;
    }

    initClk();
    int remaining = (int)remaining_arg;
    int previous = (int)start_time_arg;

    for (;;)
    {
        int finish_requested = 0;
        if (readSyncUpdates(control_fd, &remaining, &previous,
                            &finish_requested) == -1)
        {
            perror("process clock sync");
            break;
        }
        if (finish_requested)
        {
            break;
        }

        int now = getClk();
        if (remaining > 0 && now > previous)
        {
            int elapsed = now - previous;
            remaining = elapsed >= remaining ? 0 : remaining - elapsed;
            previous = now;
        }

        usleep(1000);
    }

    close(control_fd);
    destroyClk(false);
    return 0;
}
