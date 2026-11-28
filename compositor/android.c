#define _GNU_SOURCE
#include "server.h"

#ifdef __ANDROID__
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SESSION_RECEIVER "io.github.skb8.termuxwayland/.SessionReceiver"
#define SESSION_ACTION "io.github.skb8.termuxwayland.SESSION_AVAILABLE"

struct android_discovery {
    struct wl_event_source *source;
    int socket;
};

static int announcement_requested(int fd, uint32_t mask, void *data) {
    if (!(mask & WL_EVENT_READABLE))
        return 0;

    char request[sizeof(TW_DISCOVERY_REQUEST)];
    ssize_t length = recv(fd, request, sizeof(request), 0);
    if (length == sizeof(TW_DISCOVERY_REQUEST) - 1 &&
        memcmp(request, TW_DISCOVERY_REQUEST, (size_t)length) == 0)
        bridge_announce_session(data);
    return 0;
}

static bool pairing_key_at(const char *directory, char key[TW_TOKEN_SIZE + 1]) {
    if (!directory || directory[0] != '/') {
        errno = EINVAL;
        return false;
    }

    char *path;
    if (asprintf(&path, "%s/.termux-wayland-pairing", directory) < 0)
        return false;

    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    free(path);
    if (fd < 0)
        return false;

    bool valid = false;
    struct stat entry;
    int locked;
    do {
        locked = flock(fd, LOCK_EX);
    } while (locked < 0 && errno == EINTR);
    if (locked < 0 || fstat(fd, &entry) < 0)
        goto finish;
    if (!S_ISREG(entry.st_mode) || entry.st_uid != geteuid() || (entry.st_mode & 077)) {
        errno = EACCES;
        goto finish;
    }

    if (entry.st_size == 0) {
        if (generate_token(key)) {
            ssize_t count = write(fd, key, TW_TOKEN_SIZE);
            valid = count == TW_TOKEN_SIZE;
            if (count >= 0 && !valid)
                errno = EIO;
        }
    } else if (entry.st_size == TW_TOKEN_SIZE) {
        ssize_t count = read(fd, key, TW_TOKEN_SIZE);
        if (count == TW_TOKEN_SIZE) {
            key[TW_TOKEN_SIZE] = '\0';
            valid = strspn(key, "0123456789abcdef") == TW_TOKEN_SIZE;
            if (!valid)
                errno = EINVAL;
        } else if (count >= 0) {
            errno = EIO;
        }
    } else {
        errno = EINVAL;
    }

finish:
    if (!valid) {
        int failure = errno;
        close(fd);
        errno = failure;
        return false;
    }
    return close(fd) == 0;
}

static bool read_pairing_key(const char *prefix, char key[TW_TOKEN_SIZE + 1]) {
    if (pairing_key_at(getenv("HOME"), key))
        return true;

    char *directory;
    if (asprintf(&directory, "%s/var", prefix) < 0)
        return false;
    bool available = pairing_key_at(directory, key);
    free(directory);
    return available;
}

static bool send_announcement(const char *am, const char *user, const char *endpoint,
                              const char *pairing, const char *proof) {
    pid_t child = fork();
    if (child == 0) {
        execl(am, am, "broadcast", "--user", user, "--include-stopped-packages",
              "-n", SESSION_RECEIVER, "-a", SESSION_ACTION,
              "--es", "endpoint", endpoint, "--es", "pairing", pairing,
              "--es", "proof", proof, (char *)NULL);
        _exit(EXIT_FAILURE);
    }
    if (child < 0)
        return false;

    int status;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited > 0 && WIFEXITED(status) && WEXITSTATUS(status) == EXIT_SUCCESS;
}
#endif

struct android_discovery *android_watch_sessions(struct wl_event_loop *loop, struct bridge *bridge) {
#ifdef __ANDROID__
    int listener = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0)
        return NULL;

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        .sin_port = htons(TW_DISCOVERY_PORT),
    };
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) < 0) {
        close(listener);
        return NULL;
    }

    struct android_discovery *discovery = calloc(1, sizeof(*discovery));
    if (!discovery) {
        close(listener);
        return NULL;
    }
    discovery->socket = listener;
    discovery->source = wl_event_loop_add_fd(loop, listener, WL_EVENT_READABLE,
                                             announcement_requested, bridge);
    if (!discovery->source) {
        android_stop_watching(discovery);
        return NULL;
    }
    return discovery;
#else
    (void)loop;
    (void)bridge;
    return NULL;
#endif
}

void android_stop_watching(struct android_discovery *discovery) {
#ifdef __ANDROID__
    if (!discovery)
        return;
    if (discovery->source)
        wl_event_source_remove(discovery->source);
    close(discovery->socket);
    free(discovery);
#else
    (void)discovery;
#endif
}

void android_announce_session(const char *endpoint, const char *proof) {
#ifdef __ANDROID__
    const char *prefix = getenv("PREFIX");
    if (!prefix || prefix[0] != '/') {
        fputs("Automatic connection needs the Termux PREFIX environment variable.\n", stderr);
        return;
    }

    char *am;
    char *termux_am;
    if (asprintf(&am, "%s/bin/am", prefix) < 0)
        return;
    if (asprintf(&termux_am, "%s/bin/termux-am", prefix) < 0) {
        free(am);
        return;
    }
    bool has_am = access(am, X_OK) == 0;
    bool has_termux_am = access(termux_am, X_OK) == 0;
    if (!has_am && !has_termux_am) {
        fputs("Automatic connection needs am or termux-am. Run pkg install termux-am.\n", stderr);
        goto finish;
    }
    const char *user = getenv("TERMUX__USER_ID");
    char user_number[16];
    if (!user || !*user || user[strspn(user, "0123456789")]) {
        // Android user profiles are allocated UIDs in blocks of 100,000.
        snprintf(user_number, sizeof(user_number), "%u", (unsigned int)getuid() / 100000);
        user = user_number;
    }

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
        char pairing[TW_TOKEN_SIZE + 1];
        if (!read_pairing_key(prefix, pairing)) {
            fprintf(stderr, "Could not open the Termux Wayland pairing key: %s. Use the connection code.\n",
                    strerror(errno));
            _exit(EXIT_FAILURE);
        }

        bool sent = has_am && send_announcement(am, user, endpoint, pairing, proof);
        if (!sent && has_termux_am)
            sent = send_announcement(termux_am, user, endpoint, pairing, proof);
        if (!sent)
            fputs("Could not announce the session with am or termux-am. Use the connection code.\n",
                  stderr);
        _exit(sent ? EXIT_SUCCESS : EXIT_FAILURE);
    }

    if (child > 0) {
        int status;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS)
            fputs("Could not announce the session to Android. Use the connection code.\n", stderr);
    } else {
        fputs("Could not announce the session to Android. Use the connection code.\n", stderr);
    }
finish:
    free(termux_am);
    free(am);
#else
    (void)endpoint;
    (void)proof;
#endif
}
