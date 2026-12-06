#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-protocol.h>

#include "server.h"
#include "xwayland.h"

uint32_t monotonic_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

static void send_output(struct wl_resource *resource, struct server *server) {
    wl_output_send_geometry(resource, 0, 0, 0, 0, WL_OUTPUT_SUBPIXEL_UNKNOWN,
                            "Termux Wayland", "Android", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
                        server->width, server->height, 60000);
    if (wl_resource_get_version(resource) >= 2) {
        wl_output_send_scale(resource, 1);
        wl_output_send_done(resource);
    }
}

static void remove_output(struct wl_resource *resource) {
    wl_list_remove(wl_resource_get_link(resource));
}

static void bind_output(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    struct server *server = data;
    struct wl_resource *resource = wl_resource_create(client, &wl_output_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }

    wl_resource_set_implementation(resource, NULL, server, remove_output);
    wl_list_insert(&server->output_resources, wl_resource_get_link(resource));
    send_output(resource, server);
    if (server->active && wl_resource_get_client(server->active->resource) == client)
        wl_surface_send_enter(server->active->resource, resource);
}

void resize_output(struct server *server, int width, int height) {
    if (width < 160 || height < 120 || width > TW_MAX_WIDTH || height > TW_MAX_HEIGHT ||
        width * height > TW_MAX_PIXELS ||
        (width == server->width && height == server->height))
        return;

    server->width = width;
    server->height = height;
    struct wl_resource *resource;
    wl_resource_for_each(resource, &server->output_resources)
        send_output(resource, server);
    struct surface *surface;
    wl_list_for_each(surface, &server->surfaces, link) {
        if (surface->configured && surface->toplevel)
            configure_surface(surface);
    }
    schedule_repaint(server);
}

static int paint_timer(void *data) {
    repaint(data);
    return 0;
}

static int stop(int signal_number, void *data) {
    (void)signal_number;
    wl_display_terminate(data);
    return 0;
}

static int parent_input(int fd, uint32_t mask, void *data) {
    char buffer[32];
    if ((mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) ||
        ((mask & WL_EVENT_READABLE) && read(fd, buffer, sizeof(buffer)) == 0))
        wl_display_terminate(data);
    return 0;
}

static bool prepare_runtime_directory(void) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    const char *prefix = getenv("PREFIX");
    if (!runtime && prefix) {
        char *path = NULL;
        if (asprintf(&path, "%s/tmp/termux-wayland", prefix) < 0)
            return false;
        bool created = mkdir(path, 0700) == 0 || errno == EEXIST;
        bool configured = created && setenv("XDG_RUNTIME_DIR", path, 1) == 0;
        free(path);
        if (!configured)
            return false;
        runtime = getenv("XDG_RUNTIME_DIR");
    }
    struct stat directory;
    return runtime && runtime[0] == '/' && stat(runtime, &directory) == 0 &&
           S_ISDIR(directory.st_mode);
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        puts("Usage: termux-wayland [:DISPLAY_NUMBER]\n"
             "Start the Wayland display and optionally start a rootful Xwayland server.");
        return EXIT_SUCCESS;
    }

    const char *requested = argc == 2 && argv[1][0] == ':' ? argv[1] + 1 : "";
    size_t digits = strspn(requested, "0123456789");
    unsigned long number = digits > 0 && digits <= 5 ? strtoul(requested, NULL, 10) : 0;
    if (argc != 1 && (argc != 2 || digits == 0 || digits > 5 ||
                      requested[digits] || number > 65535)) {
        fputs("Usage: termux-wayland [:DISPLAY_NUMBER] (number 0–65535)\n", stderr);
        return EXIT_FAILURE;
    }
    if (!prepare_runtime_directory()) {
        fputs("Set XDG_RUNTIME_DIR to an existing private directory. See README.md.\n", stderr);
        return EXIT_FAILURE;
    }

    const char *embedded = getenv("TERMUX_WAYLAND_EMBEDDED");
    struct server server = { .width = 960, .height = 540,
                             .embedded = embedded && strcmp(embedded, "1") == 0 };
    wl_list_init(&server.surfaces);
    wl_list_init(&server.output_resources);
    server.display = wl_display_create();
    if (!server.display)
        return EXIT_FAILURE;

    server.loop = wl_display_get_event_loop(server.display);
    server.repaint_timer = wl_event_loop_add_timer(server.loop, paint_timer, &server);
    struct wl_event_source *interrupt = wl_event_loop_add_signal(server.loop, SIGINT, stop, server.display);
    struct wl_event_source *terminate = wl_event_loop_add_signal(server.loop, SIGTERM, stop, server.display);
    struct wl_event_source *parent = server.embedded ?
        wl_event_loop_add_fd(server.loop, STDIN_FILENO, WL_EVENT_READABLE, parent_input, server.display) : NULL;
    const char *requested_socket = server.embedded ? getenv("TERMUX_WAYLAND_SOCKET") : NULL;
    const char *socket = NULL;
    if (!requested_socket) {
        socket = wl_display_add_socket_auto(server.display);
    } else if (strncmp(requested_socket, "wayland-", 8) == 0 &&
               requested_socket[8] && strspn(requested_socket + 8, "0123456789") == strlen(requested_socket + 8) &&
               wl_display_add_socket(server.display, requested_socket) == 0) {
        socket = requested_socket;
    }
    struct xwayland *xwayland = NULL;
    int status = EXIT_FAILURE;
    if (!interrupt || !terminate || !server.repaint_timer || (server.embedded && !parent)) {
        perror("Could not initialize Wayland timers and signals");
        goto finish;
    }
    if (!socket) {
        perror("Could not create the Wayland socket");
        goto finish;
    }
    if (wl_display_init_shm(server.display) < 0 || init_surfaces(&server) < 0 ||
        !wl_global_create(server.display, &wl_output_interface, 2, &server, bind_output)) {
        fputs("Could not initialize the Wayland display.\n", stderr);
        goto finish;
    }

    server.seat = seat_create(&server);
    if (!server.seat) {
        fputs("Could not initialize the seat. Check the XKB keymap.\n", stderr);
        goto finish;
    }

    printf("WAYLAND_DISPLAY=%s\n", socket);
    server.bridge = bridge_create(&server);
    if (!server.bridge) {
        fputs("Could not initialize the Android connection.\n", stderr);
        goto finish;
    }

    if (argc == 2) {
        xwayland = xwayland_start(&server, socket, (unsigned int)number);
        if (!xwayland)
            goto finish;
    }

    if (!xwayland)
        bridge_publish(server.bridge);

    wl_display_run(server.display);
    if (xwayland_running(xwayland))
        status = EXIT_SUCCESS;

finish:
    bridge_destroy(server.bridge);
    server.bridge = NULL;
    if (interrupt)
        wl_event_source_remove(interrupt);
    if (terminate)
        wl_event_source_remove(terminate);
    if (parent)
        wl_event_source_remove(parent);
    if (server.repaint_timer)
        wl_event_source_remove(server.repaint_timer);
    server.repaint_timer = NULL;
    wl_display_destroy_clients(server.display);
    xwayland_destroy(xwayland);
    seat_destroy(server.seat);
    wl_display_destroy(server.display);
    return status;
}
