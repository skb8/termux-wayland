#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-shell-client.h"

struct client {
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_surface *surface;
    struct wl_surface *cursor;
    uint32_t cursor_serial;
    struct xdg_wm_base *shell;
    struct wl_seat *seat;
    int width;
    int height;
    int painted_width;
    int painted_height;
};

static void buffer_release(void *data, struct wl_buffer *buffer) {
    wl_buffer_destroy(buffer);
}

static const struct wl_buffer_listener buffer_listener = { buffer_release };

static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
    puts("frame done");
    wl_callback_destroy(callback);
}

static const struct wl_callback_listener frame_listener = { frame_done };

static struct wl_buffer *create_buffer(struct client *client, int width, int height, uint32_t format,
                                       void (*paint)(uint32_t *, int, int)) {
    size_t size = (size_t)width * height * 4;
    int fd = memfd_create("smoke", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0)
        exit(EXIT_FAILURE);
    uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED)
        exit(EXIT_FAILURE);
    paint(pixels, width, height);

    struct wl_shm_pool *pool = wl_shm_create_pool(client->shm, fd, (int)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4, format);
    wl_buffer_add_listener(buffer, &buffer_listener, NULL);
    wl_shm_pool_destroy(pool);
    munmap(pixels, size);
    close(fd);
    return buffer;
}

static void paint_frame(uint32_t *pixels, int width, int height) {
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            pixels[(size_t)y * width + x] = x < width / 2 ? 0xff2468b2 : 0xffb26424;
}

static void draw(struct client *client) {
    int width = client->width;
    int height = client->height;
    struct wl_buffer *buffer = create_buffer(client, width, height, WL_SHM_FORMAT_XRGB8888, paint_frame);

    struct wl_callback *callback = wl_surface_frame(client->surface);
    wl_callback_add_listener(callback, &frame_listener, NULL);
    wl_surface_attach(client->surface, buffer, 0, 0);
    wl_surface_damage_buffer(client->surface, 0, 0, width, height);
    wl_surface_commit(client->surface);
    client->painted_width = width;
    client->painted_height = height;
}

static void configure(void *data, struct xdg_surface *surface, uint32_t serial) {
    struct client *client = data;
    xdg_surface_ack_configure(surface, serial);
    if (client->width != client->painted_width || client->height != client->painted_height)
        draw(client);
}

static const struct xdg_surface_listener surface_listener = { configure };

static void toplevel_configure(void *data, struct xdg_toplevel *top, int32_t width,
                               int32_t height, struct wl_array *states) {
    struct client *client = data;
    client->width = width;
    client->height = height;
    printf("configure %d %d\n", width, height);
}

static void toplevel_close(void *data, struct xdg_toplevel *top) {
    exit(EXIT_SUCCESS);
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

static struct xkb_state *keyboard_state;

static void keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int32_t fd, uint32_t size) {
    if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0) {
        char *data = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (data == MAP_FAILED)
            exit(EXIT_FAILURE);
        struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        struct xkb_keymap *map = xkb_keymap_new_from_string(context, data, XKB_KEYMAP_FORMAT_TEXT_V1,
                                                           XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (!map)
            exit(EXIT_FAILURE);
        xkb_state_unref(keyboard_state);
        keyboard_state = xkb_state_new(map);
        xkb_keymap_unref(map);
        xkb_context_unref(context);
        munmap(data, size);
        puts("keymap");
    }
    close(fd);
}

static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                           struct wl_surface *surface, struct wl_array *keys) {}
static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                           struct wl_surface *surface) {}
static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                         uint32_t time, uint32_t code, uint32_t state) {
    printf("key %u %u\n", code, state);
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED && keyboard_state) {
        uint32_t character = xkb_state_key_get_utf32(keyboard_state, code + 8);
        if (character >= 0xa0)
            printf("text U+%04X\n", character);
    }
}
static void modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t depressed,
                      uint32_t latched, uint32_t locked, uint32_t group) {
    if (keyboard_state)
        xkb_state_update_mask(keyboard_state, depressed, latched, locked, 0, 0, group);
}
static void repeat(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay) {}

static const struct wl_keyboard_listener keyboard_listener = {
    keymap, keyboard_enter, keyboard_leave, keyboard_key, modifiers, repeat
};

static void paint_cursor(uint32_t *pixels, int width, int height) {
    pixels[0] = 0x80302010;
    pixels[width * height - 1] = 0xff305090;
}

static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y) {
    struct client *client = data;
    client->cursor_serial = serial;
    if (!client->cursor)
        client->cursor = wl_compositor_create_surface(client->compositor);
    struct wl_buffer *buffer = create_buffer(client, 4, 3, WL_SHM_FORMAT_ARGB8888, paint_cursor);
    wl_pointer_set_cursor(pointer, serial, client->cursor, 1, 2);
    wl_surface_attach(client->cursor, buffer, 0, 0);
    wl_surface_commit(client->cursor);
}
static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                          struct wl_surface *surface) {}
static void pointer_move(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    printf("pointer %d %d\n", wl_fixed_to_int(x), wl_fixed_to_int(y));
}
static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
                           uint32_t time, uint32_t button, uint32_t state) {
    struct client *client = data;
    if (button == 273 && state)
        wl_pointer_set_cursor(pointer, client->cursor_serial, NULL, 0, 0);
    printf("button %u %u\n", button, state);
}
static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis, wl_fixed_t value) {
    printf("scroll %u %d\n", axis, wl_fixed_to_int(value));
}
static void pointer_frame(void *data, struct wl_pointer *pointer) {}
static void pointer_source(void *data, struct wl_pointer *pointer, uint32_t source) {}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_move,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_source,
};

static void touch_down(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
                       struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    printf("touch down %d\n", id);
}
static void touch_up(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, int32_t id) {
    printf("touch up %d\n", id);
}
static void touch_move(void *data, struct wl_touch *touch, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    printf("touch move %d\n", id);
}
static void touch_frame(void *data, struct wl_touch *touch) {}
static void touch_cancel(void *data, struct wl_touch *touch) {
    puts("touch cancel");
}

static const struct wl_touch_listener touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_move,
    .frame = touch_frame,
    .cancel = touch_cancel,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t capabilities) {
    if (capabilities & WL_SEAT_CAPABILITY_KEYBOARD)
        wl_keyboard_add_listener(wl_seat_get_keyboard(seat), &keyboard_listener, NULL);
    if (capabilities & WL_SEAT_CAPABILITY_POINTER)
        wl_pointer_add_listener(wl_seat_get_pointer(seat), &pointer_listener, data);
    if (capabilities & WL_SEAT_CAPABILITY_TOUCH)
        wl_touch_add_listener(wl_seat_get_touch(seat), &touch_listener, NULL);
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {}

static const struct wl_seat_listener seat_listener = { seat_capabilities, seat_name };

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
                            const char *interface, uint32_t version) {
    struct client *client = data;
    if (strcmp(interface, "wl_compositor") == 0)
        client->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    else if (strcmp(interface, "wl_shm") == 0)
        client->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    else if (strcmp(interface, "xdg_wm_base") == 0)
        client->shell = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    else if (strcmp(interface, "wl_seat") == 0) {
        client->seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
        wl_seat_add_listener(client->seat, &seat_listener, client);
    }
}

static void registry_remove(void *data, struct wl_registry *registry, uint32_t name) {}

static const struct wl_registry_listener registry_listener = { registry_global, registry_remove };

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct wl_display *display = wl_display_connect(NULL);
    struct client client = {0};
    if (!display)
        return EXIT_FAILURE;
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, &client);
    if (wl_display_roundtrip(display) < 0 || !client.compositor || !client.shm || !client.shell || !client.seat)
        return EXIT_FAILURE;

    client.surface = wl_compositor_create_surface(client.compositor);
    struct xdg_surface *surface = xdg_wm_base_get_xdg_surface(client.shell, client.surface);
    struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(surface);
    xdg_surface_add_listener(surface, &surface_listener, &client);
    xdg_toplevel_add_listener(toplevel, &toplevel_listener, &client);
    wl_surface_commit(client.surface);

    while (wl_display_dispatch(display) >= 0) {}
    xkb_state_unref(keyboard_state);
    wl_display_disconnect(display);
    return EXIT_FAILURE;
}
