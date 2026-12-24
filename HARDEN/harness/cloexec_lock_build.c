/* cloexec_lock_build.c : falsifier for H-019.
 *
 * The depot lock fd (and the other depot handles) must be close-on-exec, so
 * a helper the host exec's does not inherit an open handle on the depot.
 * This opens a writable store, which takes the exclusive lock, then forks and
 * exec's a shell that lists its own inherited fds.  Only an fd opened without
 * O_CLOEXEC survives the exec; a ".lock" target in that list means the lock
 * fd leaked into the helper.
 *
 * Linux only: it reads /proc/self/fd in the exec'd helper.
 */

#include "cas.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <depot>\n", argv[0]);
        return 2;
    }

    struct cas *store = cas_new(argv[1]);

    if (!store) {
        fprintf(stderr, "cas_new failed\n");
        return 2;
    }

    pid_t pid = fork();

    if (pid == 0) {
        /* After exec, every close-on-exec fd is gone; whatever readlink
         * still resolves was inherited. */
        execlp("sh", "sh", "-c",
               "for f in /proc/self/fd/*; do readlink \"$f\"; done",
               (char *)NULL);
        _exit(127);
    }

    int status = 0;

    if (pid > 0)
        waitpid(pid, &status, 0);

    cas_free(store);
    return 0;
}
