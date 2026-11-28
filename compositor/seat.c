#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

#include "server.h"

enum { KEY_COUNT = 768, BUTTON_LEFT = 272, BUTTON_COUNT = 8, TOUCH_COUNT = 32 };

struct seat {
    struct server *server;
    struct surface *focus;
    struct surface *cursor_surface;
    uint32_t pointer_serial;
    int cursor_hot_x, cursor_hot_y;
    int cursor_touch;
    bool cursor_hidden;
    struct wl_list keyboards;
    struct wl_list pointers;
    struct wl_list touches;
    struct xkb_state *xkb;
    FILE *keymap;
    size_t keymap_size;
    bool keys[KEY_COUNT];
    bool buttons[BUTTON_COUNT];
    bool contacts[TOUCH_COUNT];
    int pointer_x;
    int pointer_y;
    struct {
        uint32_t depressed, latched, locked, group;
    } modifiers;
};

static uint32_t serial(struct seat *seat) {
    return wl_display_next_serial(seat->server->display);
}

static bool focused_resource(struct seat *seat, struct wl_resource *resource) {
    return seat->focus && seat->focus->resource &&
           wl_resource_get_client(seat->focus->resource) == wl_resource_get_client(resource);
}

static void local_coords(struct seat *seat, int x, int y, wl_fixed_t *lx, wl_fixed_t *ly) {
    int left, top, width, height;
    surface_bounds(seat->focus, &left, &top, &width, &height);
    *lx = wl_fixed_from_double((double)x * (seat->server->width - 1) / TW_COORD_MAX - left);
    *ly = wl_fixed_from_double((double)y * (seat->server->height - 1) / TW_COORD_MAX - top);
}

static void send_modifiers(struct seat *seat, struct wl_resource *resource, uint32_t sequence) {
    wl_keyboard_send_modifiers(resource, sequence, seat->modifiers.depressed,
        seat->modifiers.latched, seat->modifiers.locked, seat->modifiers.group);
}

static void keyboard_enter(struct seat *seat, struct wl_resource *resource, uint32_t sequence) {
    uint32_t pressed[KEY_COUNT];
    size_t count = 0;
    for (uint32_t key = 0; key < KEY_COUNT; ++key)
        if (seat->keys[key])
            pressed[count++] = key;

    struct wl_array keys = { .size = count * sizeof(*pressed), .data = pressed };
    wl_keyboard_send_enter(resource, sequence, seat->focus->resource, &keys);
    send_modifiers(seat, resource, sequence);
}

static void pointer_frame(struct wl_resource *resource) {
    if (wl_resource_get_version(resource) >= WL_POINTER_FRAME_SINCE_VERSION)
        wl_pointer_send_frame(resource);
}

static void pointer_enter(struct seat *seat, struct wl_resource *resource) {
    wl_fixed_t x, y;
    local_coords(seat, seat->pointer_x, seat->pointer_y, &x, &y);
    wl_pointer_send_enter(resource, seat->pointer_serial, seat->focus->resource, x, y);
    pointer_frame(resource);
}

static void key(struct seat *seat, int code, bool down) {
    if (code <= 0 || code >= KEY_COUNT || seat->keys[code] == down)
        return;

    seat->keys[code] = down;
    uint32_t sequence = serial(seat);
    uint32_t time = monotonic_ms();
    struct wl_resource *resource;
    wl_resource_for_each(resource, &seat->keyboards) {
        if (focused_resource(seat, resource))
            wl_keyboard_send_key(resource, sequence, time, (uint32_t)code, down);
    }

    xkb_state_update_key(seat->xkb, code + 8, down ? XKB_KEY_DOWN : XKB_KEY_UP);
    uint32_t depressed = xkb_state_serialize_mods(seat->xkb, XKB_STATE_MODS_DEPRESSED);
    uint32_t latched = xkb_state_serialize_mods(seat->xkb, XKB_STATE_MODS_LATCHED);
    uint32_t locked = xkb_state_serialize_mods(seat->xkb, XKB_STATE_MODS_LOCKED);
    uint32_t group = xkb_state_serialize_layout(seat->xkb, XKB_STATE_LAYOUT_EFFECTIVE);
    if (depressed == seat->modifiers.depressed && latched == seat->modifiers.latched &&
        locked == seat->modifiers.locked && group == seat->modifiers.group)
        return;

    seat->modifiers.depressed = depressed;
    seat->modifiers.latched = latched;
    seat->modifiers.locked = locked;
    seat->modifiers.group = group;
    wl_resource_for_each(resource, &seat->keyboards) {
        if (focused_resource(seat, resource))
            send_modifiers(seat, resource, sequence);
    }
}

static void button(struct seat *seat, int code, bool down) {
    if (code < BUTTON_LEFT || code >= BUTTON_LEFT + BUTTON_COUNT ||
        down == seat->buttons[code - BUTTON_LEFT])
        return;

    seat->buttons[code - BUTTON_LEFT] = down;
    uint32_t sequence = serial(seat);
    uint32_t time = monotonic_ms();
    struct wl_resource *resource;
    wl_resource_for_each(resource, &seat->pointers) {
        if (focused_resource(seat, resource)) {
            wl_pointer_send_button(resource, sequence, time, (uint32_t)code, down);
            pointer_frame(resource);
        }
    }
}

static void touch_cancel(struct seat *seat) {
    bool active = false;
    for (int id = 0; id < TOUCH_COUNT; ++id) {
        active |= seat->contacts[id];
        seat->contacts[id] = false;
    }
    seat->cursor_touch = -1;
    if (!active)
        return;

    struct wl_resource *resource;
    wl_resource_for_each(resource, &seat->touches) {
        if (focused_resource(seat, resource))
            wl_touch_send_cancel(resource);
    }
}

static void reset_input(struct seat *seat) {
    touch_cancel(seat);
    for (int keycode = 1; keycode < KEY_COUNT; ++keycode)
        if (seat->keys[keycode])
            key(seat, keycode, false);
    for (int code = BUTTON_LEFT; code < BUTTON_LEFT + BUTTON_COUNT; ++code)
        if (seat->buttons[code - BUTTON_LEFT])
            button(seat, code, false);
}

void seat_focus(struct seat *seat, struct surface *surface) {
    if (!seat || seat->focus == surface)
        return;

    touch_cancel(seat);
    for (int code = BUTTON_LEFT; code < BUTTON_LEFT + BUTTON_COUNT; ++code)
        if (seat->buttons[code - BUTTON_LEFT])
            button(seat, code, false);

    struct wl_resource *resource;
    uint32_t sequence = serial(seat);
    wl_resource_for_each(resource, &seat->keyboards) {
        if (focused_resource(seat, resource))
            wl_keyboard_send_leave(resource, sequence, seat->focus->resource);
    }
    wl_resource_for_each(resource, &seat->pointers) {
        if (focused_resource(seat, resource)) {
            wl_pointer_send_leave(resource, sequence, seat->focus->resource);
            pointer_frame(resource);
        }
    }

    seat->focus = surface;
    seat->cursor_surface = NULL;
    seat->cursor_hidden = false;
    seat->cursor_hot_x = seat->cursor_hot_y = 0;
    bridge_cursor_changed(seat->server->bridge, true);
    sequence = serial(seat);
    seat->pointer_serial = sequence;
    wl_resource_for_each(resource, &seat->keyboards) {
        if (focused_resource(seat, resource))
            keyboard_enter(seat, resource, sequence);
    }
    wl_resource_for_each(resource, &seat->pointers) {
        if (focused_resource(seat, resource))
            pointer_enter(seat, resource);
    }
}

static bool valid_position(int x, int y) {
    return x >= 0 && x <= TW_COORD_MAX && y >= 0 && y <= TW_COORD_MAX;
}

static void move_cursor(struct seat *seat, int x, int y) {
    if (x == seat->pointer_x && y == seat->pointer_y)
        return;
    seat->pointer_x = x;
    seat->pointer_y = y;
    bridge_cursor_changed(seat->server->bridge, false);
}

static void pointer_move(struct seat *seat, int x, int y) {
    if (!valid_position(x, y))
        return;

    move_cursor(seat, x, y);
    if (!seat->focus)
        return;

    wl_fixed_t lx, ly;
    local_coords(seat, x, y, &lx, &ly);
    uint32_t time = monotonic_ms();
    struct wl_resource *resource;
    wl_resource_for_each(resource, &seat->pointers) {
        if (focused_resource(seat, resource)) {
            wl_pointer_send_motion(resource, time, lx, ly);
            pointer_frame(resource);
        }
    }
}

static void scroll(struct seat *seat, int horizontal, int vertical, bool wheel) {
    if (horizontal < -4096 || horizontal > 4096 || vertical < -4096 || vertical > 4096)
        return;

    uint32_t time = monotonic_ms();
    struct wl_resource *resource;
    wl_resource_for_each(resource, &seat->pointers) {
        if (!focused_resource(seat, resource))
            continue;
        if (wl_resource_get_version(resource) >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION)
            wl_pointer_send_axis_source(resource, wheel ? WL_POINTER_AXIS_SOURCE_WHEEL :
                                                        WL_POINTER_AXIS_SOURCE_CONTINUOUS);
        if (horizontal)
            wl_pointer_send_axis(resource, time, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_int(horizontal));
        if (vertical)
            wl_pointer_send_axis(resource, time, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(vertical));
        pointer_frame(resource);
    }
}

static void touch(struct seat *seat, uint32_t type, int id, int x, int y) {
    if (!seat->focus || id < 0 || id >= TOUCH_COUNT || !valid_position(x, y))
        return;

    bool down = type == TW_TOUCH_DOWN;
    if (down == seat->contacts[id])
        return;

    if (type != TW_TOUCH_MOVE)
        seat->contacts[id] = down;
    if (down && seat->cursor_touch < 0)
        seat->cursor_touch = id;
    if (id == seat->cursor_touch) {
        move_cursor(seat, x, y);
        if (type == TW_TOUCH_UP)
            seat->cursor_touch = -1;
    }

    wl_fixed_t lx, ly;
    local_coords(seat, x, y, &lx, &ly);
    uint32_t time = monotonic_ms();
    uint32_t sequence = serial(seat);
    struct wl_resource *resource;
    wl_resource_for_each(resource, &seat->touches) {
        if (!focused_resource(seat, resource))
            continue;
        if (down)
            wl_touch_send_down(resource, sequence, time, seat->focus->resource, id, lx, ly);
        else if (type == TW_TOUCH_UP)
            wl_touch_send_up(resource, sequence, time, id);
        else
            wl_touch_send_motion(resource, time, id, lx, ly);
        wl_touch_send_frame(resource);
    }
}

static void text_key(struct seat *seat, int code, bool shift) {
    enum { LEFT_SHIFT = 42, RIGHT_SHIFT = 54 };
    if (code <= 0 || code >= KEY_COUNT || seat->keys[code])
        return;

    bool temporary_shift = shift && !seat->keys[LEFT_SHIFT] && !seat->keys[RIGHT_SHIFT];
    if (temporary_shift)
        key(seat, LEFT_SHIFT, true);
    key(seat, code, true);
    key(seat, code, false);
    if (temporary_shift)
        key(seat, LEFT_SHIFT, false);
}

void seat_input(struct seat *seat, uint32_t type, int a, int b, int c) {
    switch (type) {
    case TW_POINTER_MOVE: pointer_move(seat, a, b); break;
    case TW_POINTER_BUTTON: button(seat, a, b != 0); break;
    case TW_POINTER_SCROLL: scroll(seat, a, b, c != 0); break;
    case TW_TOUCH_DOWN:
    case TW_TOUCH_MOVE:
    case TW_TOUCH_UP: touch(seat, type, a, b, c); break;
    case TW_TOUCH_CANCEL: touch_cancel(seat); break;
    case TW_KEY: key(seat, a, b != 0); break;
    case TW_RESET_INPUT: reset_input(seat); break;
    case TW_TEXT_KEY: text_key(seat, a, b != 0); break;
    }
}

static void release(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

struct cursor_state seat_cursor_state(const struct seat *seat) {
    return (struct cursor_state) {
        .surface = seat->cursor_surface,
        .x = seat->pointer_x,
        .y = seat->pointer_y,
        .hot_x = seat->cursor_hot_x,
        .hot_y = seat->cursor_hot_y,
        .hidden = seat->cursor_hidden,
    };
}

void seat_cursor_surface_changed(struct seat *seat, struct surface *surface, bool destroyed) {
    if (!seat || seat->cursor_surface != surface)
        return;

    if (destroyed) {
        seat->cursor_surface = NULL;
        seat->cursor_hot_x = seat->cursor_hot_y = 0;
    }
    bridge_cursor_changed(seat->server->bridge, true);
}

static void set_cursor(struct wl_client *client, struct wl_resource *resource, uint32_t sequence,
                       struct wl_resource *surface_resource, int32_t hot_x, int32_t hot_y) {
    (void)client;
    struct seat *seat = wl_resource_get_user_data(resource);
    if (!focused_resource(seat, resource) || sequence != seat->pointer_serial)
        return;

    struct surface *surface = surface_resource ? wl_resource_get_user_data(surface_resource) : NULL;
    if (surface && (surface->xdg || surface->toplevel_role)) {
        wl_resource_post_error(resource, WL_POINTER_ERROR_ROLE, "Surface already has an xdg-shell role");
        return;
    }
    if (surface)
        surface->cursor_role = true;
    seat->cursor_surface = surface;
    seat->cursor_hidden = surface == NULL;
    seat->cursor_hot_x = hot_x;
    seat->cursor_hot_y = hot_y;
    bridge_cursor_changed(seat->server->bridge, true);
}

static void remove_resource(struct wl_resource *resource) {
    wl_list_remove(wl_resource_get_link(resource));
}

static const struct wl_keyboard_interface keyboard_implementation = { .release = release };
static const struct wl_pointer_interface pointer_implementation = { .set_cursor = set_cursor, .release = release };
static const struct wl_touch_interface touch_implementation = { .release = release };

static struct wl_resource *new_device(struct wl_client *client, struct wl_resource *resource,
                                      uint32_t id, const struct wl_interface *interface,
                                      const void *implementation, struct wl_list *list) {
    struct wl_resource *device = wl_resource_create(client, interface, wl_resource_get_version(resource), id);
    if (!device) {
        wl_client_post_no_memory(client);
        return NULL;
    }
    wl_resource_set_implementation(device, implementation, wl_resource_get_user_data(resource), remove_resource);
    wl_list_insert(list, wl_resource_get_link(device));
    return device;
}

static void get_keyboard(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct seat *seat = wl_resource_get_user_data(resource);
    struct wl_resource *device = new_device(client, resource, id, &wl_keyboard_interface,
                                            &keyboard_implementation, &seat->keyboards);
    if (!device)
        return;

    wl_keyboard_send_keymap(device, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fileno(seat->keymap),
                            (uint32_t)seat->keymap_size);
    if (wl_resource_get_version(device) >= WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION)
        wl_keyboard_send_repeat_info(device, 25, 400);
    if (focused_resource(seat, device))
        keyboard_enter(seat, device, serial(seat));
}

static void get_pointer(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct seat *seat = wl_resource_get_user_data(resource);
    struct wl_resource *device = new_device(client, resource, id, &wl_pointer_interface,
                                            &pointer_implementation, &seat->pointers);
    if (device && focused_resource(seat, device))
        pointer_enter(seat, device);
}

static void get_touch(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct seat *seat = wl_resource_get_user_data(resource);
    new_device(client, resource, id, &wl_touch_interface, &touch_implementation, &seat->touches);
}

static const struct wl_seat_interface seat_implementation = {
    .get_pointer = get_pointer,
    .get_keyboard = get_keyboard,
    .get_touch = get_touch,
    .release = release,
};

static void bind_seat(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    struct wl_resource *resource = wl_resource_create(client, &wl_seat_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &seat_implementation, data, NULL);
    wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD |
                                       WL_SEAT_CAPABILITY_TOUCH);
    if (version >= WL_SEAT_NAME_SINCE_VERSION)
        wl_seat_send_name(resource, "seat0");
}

static FILE *create_keymap_file(void) {
    char *path;
    if (asprintf(&path, "%s/keymap-XXXXXX", getenv("XDG_RUNTIME_DIR")) < 0)
        return NULL;

    int fd = mkostemp(path, O_CLOEXEC);
    if (fd >= 0)
        unlink(path);
    free(path);
    if (fd < 0)
        return NULL;

    FILE *file = fdopen(fd, "w+");
    if (!file)
        close(fd);
    return file;
}

struct seat *seat_create(struct server *server) {
    struct seat *seat = calloc(1, sizeof(*seat));
    if (!seat)
        return NULL;

    seat->server = server;
    seat->pointer_x = seat->pointer_y = TW_COORD_MAX / 2;
    seat->cursor_touch = -1;
    wl_list_init(&seat->keyboards);
    wl_list_init(&seat->pointers);
    wl_list_init(&seat->touches);
    struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *map = context ? xkb_keymap_new_from_names(context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
    char *keymap = NULL;
    if (map) {
        seat->xkb = xkb_state_new(map);
        keymap = xkb_keymap_get_as_string(map, XKB_KEYMAP_FORMAT_TEXT_V1);
        xkb_keymap_unref(map);
    }
    xkb_context_unref(context);
    seat->keymap = create_keymap_file();
    if (!seat->xkb || !keymap || !seat->keymap)
        goto failure;

    seat->keymap_size = strlen(keymap) + 1;
    if (fwrite(keymap, 1, seat->keymap_size, seat->keymap) != seat->keymap_size ||
        fflush(seat->keymap) != 0 ||
        !wl_global_create(server->display, &wl_seat_interface, 5, seat, bind_seat))
        goto failure;

    free(keymap);
    return seat;

failure:
    free(keymap);
    seat_destroy(seat);
    return NULL;
}

void seat_destroy(struct seat *seat) {
    if (!seat)
        return;

    if (seat->keymap)
        fclose(seat->keymap);
    xkb_state_unref(seat->xkb);
    free(seat);
}
