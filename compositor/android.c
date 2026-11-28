#define _GNU_SOURCE
#include "server.h"

#ifdef __ANDROID__
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SESSION_RECEIVER "io.github.skb8.termuxwayland/.SessionReceiver"
#define SESSION_ACTION "io.github.skb8.termuxwayland.SESSION_AVAILABLE"

static bool write_pairing_key(const char *path) {
    char key[TW_TOKEN_SIZE + 1];
    char *temporary;
    if (!generate_token(key) || asprintf(&temporary, "%s.XXXXXX", path) < 0)
        return false;

    int fd = mkstemp(temporary);
    bool written = false;
    if (fd >= 0) {
        ssize_t count = write(fd, key, TW_TOKEN_SIZE);
        written = close(fd) == 0 && count == TW_TOKEN_SIZE &&
                  (link(temporary, path) == 0 || errno == EEXIST);
        unlink(temporary);
    }
    free(temporary);
    return written;
}

static bool read_pairing_key(char key[TW_TOKEN_SIZE + 1]) {
    const char *home = getenv("HOME");
    char *path;
    if (!home || home[0] != '/' || asprintf(&path, "%s/.termux-wayland-pairing", home) < 0)
        return false;

    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0 && errno == ENOENT && write_pairing_key(path))
        fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    free(path);
    if (fd < 0)
        return false;

    struct stat entry;
    bool valid = fstat(fd, &entry) == 0 && S_ISREG(entry.st_mode) && entry.st_uid == geteuid() &&
                 (entry.st_mode & 077) == 0 && entry.st_size == TW_TOKEN_SIZE &&
                 read(fd, key, TW_TOKEN_SIZE) == TW_TOKEN_SIZE;
    close(fd);
    if (!valid)
        return false;

    key[TW_TOKEN_SIZE] = '\0';
    return strspn(key, "0123456789abcdef") == TW_TOKEN_SIZE;
}
#endif

void android_announce_session(const char *endpoint, const char *proof) {
#ifdef __ANDROID__
    char pairing[TW_TOKEN_SIZE + 1];
    const char *prefix = getenv("PREFIX");
    if (!prefix || prefix[0] != '/')
        return;

    char *am;
    if (asprintf(&am, "%s/bin/am", prefix) < 0)
        return;
    if (access(am, X_OK) != 0 || !read_pairing_key(pairing)) {
        fputs("Automatic connection is unavailable. Use the connection code.\n", stderr);
        free(am);
        return;
    }

    const char *user = getenv("TERMUX__USER_ID");
    if (!user || !*user || user[strspn(user, "0123456789")])
        user = "0";

    pid_t child = fork();
    if (child == 0) {
        // Run am outside the Wayland event loop and leave no child to reap there.
        pid_t sender = fork();
        if (sender != 0)
            _exit(sender < 0 ? EXIT_FAILURE : EXIT_SUCCESS);

        sigset_t signals;
        sigemptyset(&signals);
        sigprocmask(SIG_SETMASK, &signals, NULL);

        int output = open("/dev/null", O_WRONLY);
        if (output >= 0) {
            dup2(output, STDOUT_FILENO);
            if (output != STDOUT_FILENO)
                close(output);
        }
        execl(am, am, "broadcast", "--user", user, "--include-stopped-packages",
              "-n", SESSION_RECEIVER, "-a", SESSION_ACTION,
              "--es", "endpoint", endpoint, "--es", "pairing", pairing,
              "--es", "proof", proof, (char *)NULL);
        _exit(EXIT_FAILURE);
    }

    if (child > 0) {
        int status;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited > 0 && (!WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS))
            fputs("Could not announce the session to Android. Use the connection code.\n", stderr);
    } else {
        fputs("Could not announce the session to Android. Use the connection code.\n", stderr);
    }
    free(am);
#else
    (void)endpoint;
    (void)proof;
#endif
}
