#ifndef TW_SERVER_H
#define TW_SERVER_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>

#include "wire.h"

struct server;
struct surface;
struct seat;
struct bridge;

struct server {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wl_event_source *repaint_timer;
    struct wl_list surfaces;
    struct wl_list output_resources;
    struct surface *active;
    struct seat *seat;
    struct bridge *bridge;
    int width;
    int height;
    bool embedded;
    bool dirty;
    bool repaint_scheduled;
};

struct surface {
    struct server *server;
    struct wl_resource *resource;
    struct wl_resource *xdg;
    struct wl_resource *toplevel;
    struct wl_list link;
    struct wl_list pending_callbacks;
    struct wl_list callbacks;
    struct wl_listener buffer_destroy;
    struct wl_resource *pending_buffer;
    uint32_t *pixels;
    struct wl_array configure_serials;
    int width;
    int height;
    int scale;
    int pending_scale;
    int transform;
    int pending_transform;
    bool has_alpha;
    bool cursor_role;
    bool toplevel_role;
    bool attach_pending;
    bool mapped;
    bool configured;
    bool acknowledged;
};

uint32_t monotonic_ms(void);
int init_surfaces(struct server *server);
void configure_surface(struct surface *surface);
void surface_bounds(const struct surface *surface, int *x, int *y, int *width, int *height);
void schedule_repaint(struct server *server);
void repaint(struct server *server);
void resize_output(struct server *server, int width, int height);

struct seat *seat_create(struct server *server);
void seat_destroy(struct seat *seat);
void seat_focus(struct seat *seat, struct surface *surface);
struct cursor_state {
    struct surface *surface;
    int x, y, hot_x, hot_y;
    bool hidden;
};
struct cursor_state seat_cursor_state(const struct seat *seat);
void seat_cursor_surface_changed(struct seat *seat, struct surface *surface, bool destroyed);
void seat_input(struct seat *seat, uint32_t type, int a, int b, int c);

bool generate_token(char token[TW_TOKEN_SIZE + 1]);
struct android_discovery;
struct android_discovery *android_watch_sessions(struct wl_event_loop *loop, struct bridge *bridge);
void android_stop_watching(struct android_discovery *discovery);
void android_announce_session(const char *endpoint, const char *proof);

struct bridge *bridge_create(struct server *server);
void bridge_publish(struct bridge *bridge);
void bridge_announce_session(struct bridge *bridge);
void bridge_destroy(struct bridge *bridge);
void bridge_cursor_changed(struct bridge *bridge, bool image_changed);
void bridge_present(struct bridge *bridge);

#endif
