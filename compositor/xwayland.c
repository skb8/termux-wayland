#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "server.h"
#include "xwayland.h"

struct xwayland {
    struct server *server;
    struct wl_event_source *child_event;
    struct wl_event_source *ready_event;
    pid_t child;
    int ready_fd;
    char *authority;
    char display[12];
    char ready_number[12];
    size_t ready_size;
    bool failed;
};

static bool write_field(FILE *file, const void *bytes, uint16_t length) {
    unsigned char header[] = { (unsigned char)(length >> 8), (unsigned char)length };
    return fwrite(header, 1, sizeof(header), file) == sizeof(header) &&
           fwrite(bytes, 1, length, file) == length;
}

static bool create_authority(struct xwayland *xwayland) {
    unsigned char cookie[16];
    FILE *random = fopen("/dev/urandom", "re");
    if (!random)
        return false;

    size_t count = fread(cookie, 1, sizeof(cookie), random);
    fclose(random);
    if (count != sizeof(cookie))
        return false;

    if (asprintf(&xwayland->authority, "%s/Xauthority-%s-XXXXXX", getenv("XDG_RUNTIME_DIR"),
                 xwayland->display + 1) < 0)
        return false;

    int fd = mkstemp(xwayland->authority);
    if (fd < 0) {
        free(xwayland->authority);
        xwayland->authority = NULL;
        return false;
    }

    FILE *file = fdopen(fd, "wb");
    if (!file) {
        close(fd);
        return false;
    }

    // FamilyWild lets Xlib match the local display without depending on the hostname.
    unsigned char family[] = { 0xff, 0xff };
    const char method[] = "MIT-MAGIC-COOKIE-1";
    const char *number = xwayland->display + 1;
    bool written = fwrite(family, 1, sizeof(family), file) == sizeof(family) &&
                   write_field(file, "", 0) &&
                   write_field(file, number, (uint16_t)strlen(number)) &&
                   write_field(file, method, sizeof(method) - 1) &&
                   write_field(file, cookie, sizeof(cookie));
    return fclose(file) == 0 && written;
}

static void close_ready_pipe(struct xwayland *xwayland) {
    if (xwayland->ready_event) {
        wl_event_source_remove(xwayland->ready_event);
        xwayland->ready_event = NULL;
    }
    if (xwayland->ready_fd >= 0) {
        close(xwayland->ready_fd);
        xwayland->ready_fd = -1;
    }
}

static int display_ready(int fd, uint32_t events, void *data) {
    (void)events;
    struct xwayland *xwayland = data;
    size_t remaining = sizeof(xwayland->ready_number) - xwayland->ready_size;
    ssize_t count = read(fd, xwayland->ready_number + xwayland->ready_size, remaining);
    if (count > 0) {
        xwayland->ready_size += (size_t)count;
        size_t digits = strlen(xwayland->display + 1);
        if (xwayland->ready_size == digits + 1 && xwayland->ready_number[digits] == '\n' &&
            memcmp(xwayland->ready_number, xwayland->display + 1, digits) == 0) {
            printf("DISPLAY=%s\nXAUTHORITY=%s\n", xwayland->display, xwayland->authority);
            fflush(stdout);
            close_ready_pipe(xwayland);
        } else if (xwayland->ready_size <= digits) {
            return 0;
        } else {
            xwayland->failed = true;
            fputs("Xwayland returned an unexpected display number.\n", stderr);
            close_ready_pipe(xwayland);
            wl_display_terminate(xwayland->server->display);
        }
    } else if (count == 0 || (errno != EAGAIN && errno != EINTR)) {
        xwayland->failed = true;
        fputs("Xwayland closed its readiness pipe before starting.\n", stderr);
        close_ready_pipe(xwayland);
        wl_display_terminate(xwayland->server->display);
    }
    return 0;
}

static int child_exited(int signal_number, void *data) {
    (void)signal_number;
    struct xwayland *xwayland = data;
    if (waitpid(xwayland->child, NULL, WNOHANG) != xwayland->child)
        return 0;

    xwayland->child = 0;
    fprintf(stderr, "Xwayland on %s exited.\n", xwayland->display);
    wl_display_terminate(xwayland->server->display);
    return 0;
}

struct xwayland *xwayland_start(struct server *server, const char *socket, unsigned int number) {
    struct xwayland *xwayland = calloc(1, sizeof(*xwayland));
    if (!xwayland)
        return NULL;

    xwayland->server = server;
    xwayland->ready_fd = -1;
    snprintf(xwayland->display, sizeof(xwayland->display), ":%u", number);
    if (!create_authority(xwayland)) {
        fputs("Could not create Xwayland's authority file.\n", stderr);
        goto failure;
    }

    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC | O_NONBLOCK) < 0) {
        perror("Could not create Xwayland's readiness pipe");
        goto failure;
    }
    xwayland->ready_fd = pipe_fds[0];
    xwayland->ready_event = wl_event_loop_add_fd(server->loop, xwayland->ready_fd,
                                                WL_EVENT_READABLE, display_ready, xwayland);
    xwayland->child_event = wl_event_loop_add_signal(server->loop, SIGCHLD, child_exited, xwayland);
    if (!xwayland->ready_event || !xwayland->child_event) {
        close(pipe_fds[1]);
        goto failure;
    }

    xwayland->child = fork();
    if (xwayland->child == 0) {
        char fd[16];
        char size[32];
        snprintf(fd, sizeof(fd), "%d", pipe_fds[1]);
        snprintf(size, sizeof(size), "%dx%d", server->width, server->height);
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        sigaddset(&signals, SIGCHLD);
        if (sigprocmask(SIG_UNBLOCK, &signals, NULL) < 0 ||
            fcntl(pipe_fds[1], F_SETFD, 0) < 0 ||
            setenv("WAYLAND_DISPLAY", socket, 1) < 0 || unsetenv("WAYLAND_SOCKET") < 0) {
            perror("Could not prepare the Xwayland process");
            _exit(EXIT_FAILURE);
        }
        execlp("Xwayland", "Xwayland", xwayland->display, "-shm", "-geometry", size,
               "-noreset", "-nolisten", "tcp", "-auth", xwayland->authority, "-displayfd", fd, (char *)NULL);
        perror("Could not start Xwayland (install the xwayland package)");
        _exit(EXIT_FAILURE);
    }

    close(pipe_fds[1]);
    if (xwayland->child < 0) {
        perror("Could not fork Xwayland");
        goto failure;
    }
    return xwayland;

failure:
    xwayland_destroy(xwayland);
    return NULL;
}

bool xwayland_running(const struct xwayland *xwayland) {
    return !xwayland || (xwayland->child > 0 && !xwayland->failed);
}

void xwayland_destroy(struct xwayland *xwayland) {
    if (!xwayland)
        return;

    close_ready_pipe(xwayland);
    if (xwayland->child_event)
        wl_event_source_remove(xwayland->child_event);
    if (xwayland->child > 0) {
        kill(xwayland->child, SIGTERM);
        while (waitpid(xwayland->child, NULL, 0) < 0 && errno == EINTR) {}
    }
    if (xwayland->authority) {
        unlink(xwayland->authority);
        free(xwayland->authority);
    }
    free(xwayland);
}
