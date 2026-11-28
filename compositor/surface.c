#include <stdlib.h>
#include <string.h>
#include <wayland-server-protocol.h>

#include "server.h"
#include "xdg-shell-server.h"

static void schedule_update(struct server *server);

static void destroy_request(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    wl_resource_destroy(resource);
}

static void remove_callback(struct wl_resource *resource) {
    wl_list_remove(wl_resource_get_link(resource));
}

static void destroy_callbacks(struct wl_list *list) {
    struct wl_resource *resource, *next;
    wl_resource_for_each_safe(resource, next, list)
        wl_resource_destroy(resource);
}

static void set_active(struct server *server, struct surface *surface) {
    if (server->active == surface)
        return;

    struct surface *previous = server->active;
    struct wl_resource *output;
    wl_resource_for_each(output, &server->output_resources) {
        if (previous && previous->resource &&
            wl_resource_get_client(output) == wl_resource_get_client(previous->resource))
            wl_surface_send_leave(previous->resource, output);
        if (surface && wl_resource_get_client(output) == wl_resource_get_client(surface->resource))
            wl_surface_send_enter(surface->resource, output);
    }
    server->active = surface;
    seat_focus(server->seat, surface);
    if (previous && previous->mapped)
        configure_surface(previous);
    if (surface)
        configure_surface(surface);
    schedule_repaint(server);
}

static void unmap(struct surface *surface) {
    struct server *server = surface->server;
    surface->mapped = false;
    surface->configured = false;
    surface->acknowledged = false;
    surface->configure_serials.size = 0;
    if (server->active != surface)
        return;

    struct surface *candidate;
    wl_list_for_each(candidate, &server->surfaces, link) {
        if (candidate->mapped) {
            set_active(server, candidate);
            return;
        }
    }
    set_active(server, NULL);
}

static void forget_buffer(struct surface *surface) {
    if (surface->pending_buffer) {
        wl_list_remove(&surface->buffer_destroy.link);
        surface->pending_buffer = NULL;
    }
}

static void buffer_destroyed(struct wl_listener *listener, void *data) {
    (void)data;
    struct surface *surface = wl_container_of(listener, surface, buffer_destroy);
    forget_buffer(surface);
    surface->attach_pending = false;
}

static void destroy_surface(struct wl_resource *resource) {
    struct surface *surface = wl_resource_get_user_data(resource);
    surface->resource = NULL;
    seat_cursor_surface_changed(surface->server->seat, surface, true);
    unmap(surface);
    if (surface->xdg)
        wl_resource_set_user_data(surface->xdg, NULL);
    if (surface->toplevel)
        wl_resource_set_user_data(surface->toplevel, NULL);
    forget_buffer(surface);
    destroy_callbacks(&surface->pending_callbacks);
    destroy_callbacks(&surface->callbacks);
    wl_array_release(&surface->configure_serials);
    wl_list_remove(&surface->link);
    free(surface->pixels);
    free(surface);
}

static void attach(struct wl_client *client, struct wl_resource *resource,
                   struct wl_resource *buffer, int32_t x, int32_t y) {
    (void)client;
    (void)x;
    (void)y;
    struct surface *surface = wl_resource_get_user_data(resource);
    forget_buffer(surface);
    surface->attach_pending = true;
    surface->pending_buffer = buffer;
    if (buffer)
        wl_resource_add_destroy_listener(buffer, &surface->buffer_destroy);
}

static void frame(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct surface *surface = wl_resource_get_user_data(resource);
    struct wl_resource *callback = wl_resource_create(client, &wl_callback_interface, 1, id);
    if (!callback) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(callback, NULL, NULL, remove_callback);
    wl_list_insert(surface->pending_callbacks.prev, wl_resource_get_link(callback));
}

static void damage(struct wl_client *client, struct wl_resource *resource, int32_t x,
                   int32_t y, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)x; (void)y; (void)width; (void)height;
}

static void region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *area) {
    (void)client; (void)resource; (void)area;
}

static void transform(struct wl_client *client, struct wl_resource *resource, int32_t value) {
    (void)client;
    struct surface *surface = wl_resource_get_user_data(resource);
    if (value < WL_OUTPUT_TRANSFORM_NORMAL || value > WL_OUTPUT_TRANSFORM_FLIPPED_270) {
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_TRANSFORM, "Invalid buffer transform");
        return;
    }
    surface->pending_transform = value;
}

static void scale(struct wl_client *client, struct wl_resource *resource, int32_t value) {
    (void)client;
    struct surface *surface = wl_resource_get_user_data(resource);
    if (value < 1) {
        wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_SCALE, "Invalid buffer scale");
        return;
    }
    surface->pending_scale = value;
}

static bool copy_buffer(struct surface *surface, struct wl_resource *resource) {
    struct wl_shm_buffer *buffer = wl_shm_buffer_get(resource);
    if (!buffer) {
        wl_resource_post_error(surface->resource, WL_SURFACE_ERROR_INVALID_SIZE, "A wl_shm buffer is required");
        return false;
    }
    int width = wl_shm_buffer_get_width(buffer);
    int height = wl_shm_buffer_get_height(buffer);
    int stride = wl_shm_buffer_get_stride(buffer);
    uint32_t format = wl_shm_buffer_get_format(buffer);
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        stride < width * 4 || (format != WL_SHM_FORMAT_XRGB8888 && format != WL_SHM_FORMAT_ARGB8888)) {
        wl_resource_post_error(surface->resource, WL_SURFACE_ERROR_INVALID_SIZE, "Unsupported wl_shm buffer");
        return false;
    }

    uint32_t *pixels = realloc(surface->pixels, (size_t)width * height * sizeof(*pixels));
    if (!pixels) {
        wl_resource_post_no_memory(surface->resource);
        return false;
    }

    wl_shm_buffer_begin_access(buffer);
    const unsigned char *data = wl_shm_buffer_get_data(buffer);
    for (int y = 0; y < height; ++y)
        memcpy(pixels + (size_t)y * width, data + (size_t)y * stride, (size_t)width * 4);
    wl_shm_buffer_end_access(buffer);
    surface->pixels = pixels;
    surface->width = width;
    surface->height = height;
    surface->has_alpha = format == WL_SHM_FORMAT_ARGB8888;
    wl_buffer_send_release(resource);
    return true;
}

static void commit(struct wl_client *client, struct wl_resource *resource) {
    (void)client;
    struct surface *surface = wl_resource_get_user_data(resource);
    if (surface->toplevel && !surface->configured && !surface->pending_buffer)
        configure_surface(surface);
    if (surface->toplevel && !surface->acknowledged && surface->pending_buffer) {
        wl_resource_post_error(surface->xdg, XDG_SURFACE_ERROR_UNCONFIGURED_BUFFER, "Wait for configure before attaching a buffer");
        return;
    }

    bool cursor_changed = surface->cursor_role &&
        (surface->attach_pending || surface->scale != surface->pending_scale ||
         surface->transform != surface->pending_transform);
    surface->scale = surface->pending_scale;
    surface->transform = surface->pending_transform;
    if (surface->attach_pending) {
        if (surface->pending_buffer) {
            bool copied = copy_buffer(surface, surface->pending_buffer);
            forget_buffer(surface);
            if (!copied)
                return;
            if (surface->toplevel && !surface->mapped) {
                surface->mapped = true;
                wl_list_remove(&surface->link);
                wl_list_insert(&surface->server->surfaces, &surface->link);
                set_active(surface->server, surface);
            }
        } else {
            free(surface->pixels);
            surface->pixels = NULL;
            surface->width = 0;
            surface->height = 0;
            if (surface->mapped)
                unmap(surface);
        }
        surface->attach_pending = false;
    }
    wl_list_insert_list(surface->callbacks.prev, &surface->pending_callbacks);
    wl_list_init(&surface->pending_callbacks);
    if (surface->cursor_role) {
        if (cursor_changed)
            seat_cursor_surface_changed(surface->server->seat, surface, false);
        if (!wl_list_empty(&surface->callbacks))
            schedule_update(surface->server);
    } else {
        schedule_repaint(surface->server);
    }
}

static const struct wl_surface_interface surface_implementation = {
    .destroy = destroy_request,
    .attach = attach,
    .damage = damage,
    .frame = frame,
    .set_opaque_region = region,
    .set_input_region = region,
    .commit = commit,
    .set_buffer_transform = transform,
    .set_buffer_scale = scale,
    .damage_buffer = damage,
};

static void create_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct wl_resource *handle = wl_resource_create(client, &wl_surface_interface,
                                                    wl_resource_get_version(resource), id);
    struct surface *surface = calloc(1, sizeof(*surface));
    if (!handle || !surface) {
        if (handle)
            wl_resource_destroy(handle);
        free(surface);
        wl_client_post_no_memory(client);
        return;
    }
    surface->resource = handle;
    surface->server = wl_resource_get_user_data(resource);
    surface->pending_scale = surface->scale = 1;
    surface->buffer_destroy.notify = buffer_destroyed;
    wl_list_init(&surface->pending_callbacks);
    wl_list_init(&surface->callbacks);
    wl_array_init(&surface->configure_serials);
    wl_list_insert(&surface->server->surfaces, &surface->link);
    wl_resource_set_implementation(handle, &surface_implementation, surface, destroy_surface);
}

static const struct wl_region_interface region_implementation = {
    .destroy = destroy_request,
    .add = damage,
    .subtract = damage,
};

static void create_region(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource;
    struct wl_resource *handle = wl_resource_create(client, &wl_region_interface, 1, id);
    if (!handle) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(handle, &region_implementation, NULL, NULL);
}

static const struct wl_compositor_interface compositor_implementation = {
    .create_surface = create_surface,
    .create_region = create_region,
};

static void bind_compositor(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    struct wl_resource *resource = wl_resource_create(client, &wl_compositor_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &compositor_implementation, data, NULL);
}

void configure_surface(struct surface *surface) {
    struct wl_array states;
    wl_array_init(&states);
    if (surface == surface->server->active) {
        uint32_t *state = wl_array_add(&states, sizeof(*state));
        if (!state) {
            wl_resource_post_no_memory(surface->xdg);
            return;
        }
        *state = XDG_TOPLEVEL_STATE_ACTIVATED;
    }

    uint32_t *serial = wl_array_add(&surface->configure_serials, sizeof(*serial));
    if (!serial) {
        wl_array_release(&states);
        wl_resource_post_no_memory(surface->xdg);
        return;
    }
    *serial = wl_display_next_serial(surface->server->display);
    xdg_toplevel_send_configure(surface->toplevel, surface->server->width, surface->server->height, &states);
    xdg_surface_send_configure(surface->xdg, *serial);
    wl_array_release(&states);
    surface->configured = true;
}

static void ack_configure(struct wl_client *client, struct wl_resource *resource, uint32_t serial) {
    (void)client;
    struct surface *surface = wl_resource_get_user_data(resource);
    if (!surface)
        return;
    uint32_t *pending;
    wl_array_for_each(pending, &surface->configure_serials) {
        if (*pending != serial)
            continue;
        size_t consumed = (size_t)(pending + 1 - (uint32_t *)surface->configure_serials.data) * sizeof(*pending);
        surface->configure_serials.size -= consumed;
        memmove(surface->configure_serials.data, pending + 1, surface->configure_serials.size);
        surface->acknowledged = true;
        return;
    }
    wl_resource_post_error(resource, XDG_SURFACE_ERROR_INVALID_SERIAL, "Unknown configure serial");
}

static void no_argument(struct wl_client *client, struct wl_resource *resource) {
    (void)client; (void)resource;
}

static void object_argument(struct wl_client *client, struct wl_resource *resource, struct wl_resource *object) {
    (void)client; (void)resource; (void)object;
}

static void string_argument(struct wl_client *client, struct wl_resource *resource, const char *string) {
    (void)client; (void)resource; (void)string;
}

static void size_argument(struct wl_client *client, struct wl_resource *resource, int32_t width, int32_t height) {
    (void)client; (void)resource; (void)width; (void)height;
}

static void move_request(struct wl_client *client, struct wl_resource *resource,
                         struct wl_resource *seat, uint32_t serial) {
    (void)client; (void)resource; (void)seat; (void)serial;
}

static void resize_request(struct wl_client *client, struct wl_resource *resource,
                           struct wl_resource *seat, uint32_t serial, uint32_t edges) {
    (void)client; (void)resource; (void)seat; (void)serial; (void)edges;
}

static void window_menu(struct wl_client *client, struct wl_resource *resource,
                        struct wl_resource *seat, uint32_t serial, int32_t x, int32_t y) {
    (void)client; (void)resource; (void)seat; (void)serial; (void)x; (void)y;
}

static const struct xdg_toplevel_interface toplevel_implementation = {
    .destroy = destroy_request,
    .set_parent = object_argument,
    .set_title = string_argument,
    .set_app_id = string_argument,
    .show_window_menu = window_menu,
    .move = move_request,
    .resize = resize_request,
    .set_max_size = size_argument,
    .set_min_size = size_argument,
    .set_maximized = no_argument,
    .unset_maximized = no_argument,
    .set_fullscreen = object_argument,
    .unset_fullscreen = no_argument,
    .set_minimized = no_argument,
};

static void destroy_toplevel(struct wl_resource *resource) {
    struct surface *surface = wl_resource_get_user_data(resource);
    if (surface) {
        surface->toplevel = NULL;
        unmap(surface);
    }
}

static void get_toplevel(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    struct surface *surface = wl_resource_get_user_data(resource);
    if (!surface || surface->toplevel) {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_ALREADY_CONSTRUCTED, "Cannot create another role");
        return;
    }

    surface->toplevel = wl_resource_create(client, &xdg_toplevel_interface, 1, id);
    if (!surface->toplevel) {
        wl_client_post_no_memory(client);
        return;
    }
    surface->toplevel_role = true;
    wl_resource_set_implementation(surface->toplevel, &toplevel_implementation, surface, destroy_toplevel);
}

static void get_popup(struct wl_client *client, struct wl_resource *resource, uint32_t id,
                      struct wl_resource *parent, struct wl_resource *positioner) {
    (void)resource; (void)id; (void)parent; (void)positioner;
    wl_client_post_implementation_error(client, "This compositor supports xdg_toplevel only");
}

static void destroy_xdg(struct wl_resource *resource) {
    struct surface *surface = wl_resource_get_user_data(resource);
    if (surface)
        surface->xdg = NULL;
}

static void destroy_xdg_request(struct wl_client *client, struct wl_resource *resource) {
    struct surface *surface = wl_resource_get_user_data(resource);
    if (surface && surface->toplevel) {
        wl_resource_post_error(resource, XDG_SURFACE_ERROR_DEFUNCT_ROLE_OBJECT, "Destroy the toplevel first");
        return;
    }
    destroy_request(client, resource);
}

static const struct xdg_surface_interface xdg_implementation = {
    .destroy = destroy_xdg_request,
    .get_toplevel = get_toplevel,
    .get_popup = get_popup,
    .set_window_geometry = damage,
    .ack_configure = ack_configure,
};

static void get_xdg_surface(struct wl_client *client, struct wl_resource *resource, uint32_t id,
                            struct wl_resource *handle) {
    struct surface *surface = wl_resource_get_user_data(handle);
    if (surface->xdg || surface->cursor_role) {
        wl_resource_post_error(resource, XDG_WM_BASE_ERROR_ROLE, "Surface already has a role");
        return;
    }

    surface->xdg = wl_resource_create(client, &xdg_surface_interface, 1, id);
    if (!surface->xdg) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(surface->xdg, &xdg_implementation, surface, destroy_xdg);
}

static void create_positioner(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    (void)resource; (void)id;
    wl_client_post_implementation_error(client, "Popup positioning is unavailable");
}

static void pong(struct wl_client *client, struct wl_resource *resource, uint32_t serial) {
    (void)client; (void)resource; (void)serial;
}

static const struct xdg_wm_base_interface shell_implementation = {
    .destroy = destroy_request,
    .create_positioner = create_positioner,
    .get_xdg_surface = get_xdg_surface,
    .pong = pong,
};

static void bind_shell(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
    struct wl_resource *resource = wl_resource_create(client, &xdg_wm_base_interface, version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &shell_implementation, data, NULL);
}

int init_surfaces(struct server *server) {
    return wl_global_create(server->display, &wl_compositor_interface, 4, server, bind_compositor) &&
           wl_global_create(server->display, &xdg_wm_base_interface, 1, server, bind_shell) ? 0 : -1;
}

static void schedule_update(struct server *server) {
    if (!server->repaint_scheduled && server->repaint_timer) {
        server->repaint_scheduled = true;
        wl_event_source_timer_update(server->repaint_timer, 16);
    }
}

void schedule_repaint(struct server *server) {
    server->dirty = true;
    schedule_update(server);
}

void repaint(struct server *server) {
    server->repaint_scheduled = false;
    if (server->dirty) {
        server->dirty = false;
        bridge_present(server->bridge);
    }
    uint32_t time = monotonic_ms();
    struct surface *surface;
    wl_list_for_each(surface, &server->surfaces, link) {
        struct wl_resource *callback, *next;
        wl_resource_for_each_safe(callback, next, &surface->callbacks) {
            wl_callback_send_done(callback, time);
            wl_resource_destroy(callback);
        }
    }
}

void surface_bounds(const struct surface *surface, int *x, int *y, int *width, int *height) {
    bool rotated = surface->transform % 2 != 0;
    *width = (rotated ? surface->height : surface->width) / surface->scale;
    *height = (rotated ? surface->width : surface->height) / surface->scale;
    *x = (surface->server->width - *width) / 2;
    *y = (surface->server->height - *height) / 2;
}
