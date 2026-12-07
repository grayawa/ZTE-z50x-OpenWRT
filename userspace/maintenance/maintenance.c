/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *action = argc == 2 ? argv[1] : "status";
    if (argc > 2 || (strcmp(action, "status") && strcmp(action, "seal") && strcmp(action, "reboot"))) {
        fputs("Usage: z500-maintenance [status|seal|reboot]\n", stderr);
        return 2;
    }
    if (geteuid() != 0) {
        fputs("Use the local root console or LAN management session.\n", stderr);
        return 1;
    }
    int fd = open("/lib/apk/db/lock", O_RDONLY | O_NOFOLLOW);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        fputs("APK database lock is unavailable.\n", stderr);
        return 1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int failure = errno;
        if (failure == EWOULDBLOCK) {
            fputs("APK or another maintenance command holds the database lock.\n", stderr);
            return 75;
        }
        fputs("Could not acquire the APK database lock.\n", stderr);
        return 1;
    }

    /* Keep the same open file description locked through the ucode process. */
    execl("/usr/bin/ucode", "ucode", "/usr/libexec/z5maintenance/maintenance.uc", action, (char *)NULL);
    perror("Start Z500 maintenance");
    return 1;
}
