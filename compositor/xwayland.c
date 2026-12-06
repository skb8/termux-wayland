#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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
    int display_lock;
    char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    struct stat socket_entry;
    bool owns_socket;
    char display[12];
    char ready_number[12];
    size_t ready_size;
    bool failed;
};

static int socket_status(const struct sockaddr_un *address, socklen_t length) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return errno;

    int status = connect(fd, (const struct sockaddr *)address, length) == 0 ? 0 : errno;
    close(fd);
    return status;
}

static bool abstract_socket_is_free(const char *path) {
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    size_t length = strlen(path);
    memcpy(address.sun_path + 1, path, length);
    int status = socket_status(&address, offsetof(struct sockaddr_un, sun_path) + 1 + length);
    return status == ECONNREFUSED || status == ENOENT;
}

static bool same_socket(const char *path, const struct stat *expected) {
    struct stat current;
    return lstat(path, &current) == 0 && S_ISSOCK(current.st_mode) &&
           current.st_dev == expected->st_dev && current.st_ino == expected->st_ino;
}

static bool remove_stale_socket(const struct sockaddr_un *address) {
    struct stat entry;
    const char *path = address->sun_path;
    // Only reclaim sockets with the private permissions used by Termux Wayland.
    return lstat(path, &entry) == 0 && S_ISSOCK(entry.st_mode) &&
           entry.st_uid == geteuid() && (entry.st_mode & 0777) == 0600 &&
           socket_status(address, sizeof(*address)) == ECONNREFUSED &&
           abstract_socket_is_free(path) && same_socket(path, &entry) && unlink(path) == 0;
}

static bool lock_display(struct xwayland *xwayland, const char *socket_path) {
    char path[sizeof(xwayland->socket_path) + sizeof(".termux-wayland.lock")];
    snprintf(path, sizeof(path), "%s.termux-wayland.lock", socket_path);
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) {
        perror("Could not open the X11 display lock");
        return false;
    }

    struct stat entry;
    if (fstat(fd, &entry) < 0 || !S_ISREG(entry.st_mode) || entry.st_uid != geteuid()) {
        fputs("Invalid Termux Wayland X11 display lock.\n", stderr);
        close(fd);
        return false;
    }

    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        fprintf(stderr, "Could not lock X11 display %s: %s\n", xwayland->display, strerror(errno));
        close(fd);
        return false;
    }

    // Keep the file in place. Unlinking a lock file lets a second process lock a different inode.
    xwayland->display_lock = fd;
    return true;
}

static int bind_private_socket(int listener, const struct sockaddr_un *address) {
    mode_t previous_mask = umask(0177);
    int result = bind(listener, (const struct sockaddr *)address, sizeof(*address));
    int error = errno;
    umask(previous_mask);
    return result == 0 ? 0 : error;
}

static int create_x11_listener(struct xwayland *xwayland) {
#ifdef __ANDROID__
    const char *prefix = getenv("PREFIX");
    if (!prefix || prefix[0] != '/') {
        fputs("Set PREFIX to the Termux installation directory.\n", stderr);
        return -1;
    }
    char directory[sizeof(xwayland->socket_path)];
    int length = snprintf(directory, sizeof(directory), "%s/tmp/.X11-unix", prefix);
    if (length < 0 || (size_t)length >= sizeof(directory)) {
        fputs("The Termux X11 socket directory is too long.\n", stderr);
        return -1;
    }
#else
    const char *directory = "/tmp/.X11-unix";
#endif
    if (mkdir(directory, 01777) < 0 && errno != EEXIST) {
        perror("Could not create the X11 socket directory");
        return -1;
    }

    struct sockaddr_un address = { .sun_family = AF_UNIX };
    int path_length = snprintf(address.sun_path, sizeof(address.sun_path), "%s/X%s",
                               directory, xwayland->display + 1);
    if (path_length < 0 || (size_t)path_length >= sizeof(address.sun_path)) {
        fputs("The X11 socket path is too long.\n", stderr);
        return -1;
    }

    if (!lock_display(xwayland, address.sun_path))
        return -1;
    if (!abstract_socket_is_free(address.sun_path)) {
        fprintf(stderr, "X11 display %s has an active or inaccessible abstract socket.\n", xwayland->display);
        return -1;
    }

    int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listener < 0) {
        perror("Could not open an X11 socket");
        return -1;
    }

    int bind_error = bind_private_socket(listener, &address);
    if (bind_error == EADDRINUSE && remove_stale_socket(&address)) {
        fprintf(stderr, "Removed stale X11 socket %s.\n", address.sun_path);
        bind_error = bind_private_socket(listener, &address);
    }
    if (bind_error != 0) {
        fprintf(stderr, "Could not bind %s: %s\n", address.sun_path, strerror(bind_error));
        close(listener);
        return -1;
    }

    memcpy(xwayland->socket_path, address.sun_path, (size_t)path_length + 1);
    xwayland->owns_socket = lstat(xwayland->socket_path, &xwayland->socket_entry) == 0 &&
                            S_ISSOCK(xwayland->socket_entry.st_mode);
    if (listen(listener, 16) < 0) {
        perror("Could not listen on the X11 socket");
        close(listener);
        return -1;
    }
    return listener;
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
            printf("DISPLAY=%s\n", xwayland->display);
            close_ready_pipe(xwayland);
            bridge_publish(xwayland->server->bridge);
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
    int status;
    if (waitpid(xwayland->child, &status, WNOHANG) != xwayland->child)
        return 0;

    xwayland->child = 0;
    if (WIFSIGNALED(status))
        fprintf(stderr, "Xwayland on %s was terminated by signal %d.\n",
                xwayland->display, WTERMSIG(status));
    else
        fprintf(stderr, "Xwayland on %s exited with status %d.\n",
                xwayland->display, WEXITSTATUS(status));
    wl_display_terminate(xwayland->server->display);
    return 0;
}

struct xwayland *xwayland_start(struct server *server, const char *socket, unsigned int number) {
    struct xwayland *xwayland = calloc(1, sizeof(*xwayland));
    if (!xwayland)
        return NULL;

    xwayland->server = server;
    xwayland->ready_fd = -1;
    xwayland->display_lock = -1;
    snprintf(xwayland->display, sizeof(xwayland->display), ":%u", number);
    int listener = create_x11_listener(xwayland);
    if (listener < 0)
        goto failure;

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

    pid_t parent = getpid();
    xwayland->child = fork();
    if (xwayland->child == 0) {
#ifdef __linux__
        // Terminate Xwayland even if the compositor is killed before it can reap the child.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
        if (getppid() != parent)
            _exit(EXIT_FAILURE);
        char fd[16];
        char listener_fd[16];
        char size[32];
        snprintf(fd, sizeof(fd), "%d", pipe_fds[1]);
        snprintf(listener_fd, sizeof(listener_fd), "%d", listener);
        snprintf(size, sizeof(size), "%dx%d", server->width, server->height);
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        sigaddset(&signals, SIGCHLD);
        if (sigprocmask(SIG_UNBLOCK, &signals, NULL) < 0 ||
            fcntl(pipe_fds[1], F_SETFD, 0) < 0 || fcntl(listener, F_SETFD, 0) < 0 ||
            unsetenv("DISPLAY") < 0 ||
            setenv("WAYLAND_DISPLAY", socket, 1) < 0 || unsetenv("WAYLAND_SOCKET") < 0) {
            perror("Could not prepare the Xwayland process");
            _exit(EXIT_FAILURE);
        }
        execlp("Xwayland", "Xwayland", xwayland->display, "-shm", "-geometry", size,
               "-noreset", "-nolisten", "tcp", "-listenfd", listener_fd,
               "-displayfd", fd, (char *)NULL);
        perror("Could not start Xwayland (install the xwayland package)");
        _exit(EXIT_FAILURE);
    }

    close(pipe_fds[1]);
    close(listener);
    listener = -1;
    if (xwayland->child < 0) {
        perror("Could not fork Xwayland");
        goto failure;
    }
    return xwayland;

failure:
    if (listener >= 0)
        close(listener);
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
    if (xwayland->owns_socket && same_socket(xwayland->socket_path, &xwayland->socket_entry))
        unlink(xwayland->socket_path);
    if (xwayland->display_lock >= 0)
        close(xwayland->display_lock);
    free(xwayland);
}
