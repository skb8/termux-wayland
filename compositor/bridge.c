#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-server-protocol.h>

#include "server.h"

struct bridge {
    struct server *server;
    struct wl_event_source *listener_event;
    struct wl_event_source *peer_event;
    struct wl_event_source *auth_timer;
    struct android_discovery *discovery;
    int listener;
    unsigned int port;
    int peer;
    char token[TW_TOKEN_SIZE + 1];
    char server_proof[TW_TOKEN_SIZE + 1];
    bool authenticated;
    bool announced;
    uint32_t last_announcement;
    bool send_server_proof;
    bool published;
    bool cursor_enabled;
    bool cursor_pending;
    bool cursor_image_pending;
    bool last_was_cursor;
    bool native_output;
    bool output_limits_pending;
    unsigned char received[TW_TOKEN_SIZE + 1];
    size_t received_size;
    unsigned char *frame;
    size_t frame_capacity;
    size_t frame_size;
    size_t frame_offset;
    bool frame_pending;
};

static void prepare_output(struct bridge *bridge);

static void disconnect(struct bridge *bridge) {
    if (bridge->peer_event) {
        wl_event_source_remove(bridge->peer_event);
        bridge->peer_event = NULL;
    }
    if (bridge->peer >= 0) {
        close(bridge->peer);
        bridge->peer = -1;
    }
    if (bridge->auth_timer)
        wl_event_source_timer_update(bridge->auth_timer, 0);
    if (bridge->authenticated)
        seat_input(bridge->server->seat, TW_RESET_INPUT, 0, 0, 0);
    bridge->received_size = 0;
    bridge->authenticated = false;
    bridge->send_server_proof = false;
    bridge->cursor_enabled = false;
    bridge->native_output = bridge->output_limits_pending = false;
    bridge->cursor_pending = bridge->cursor_image_pending = bridge->last_was_cursor = false;
    bridge->frame_size = 0;
    bridge->frame_offset = 0;
    bridge->frame_pending = false;
}

static int auth_timeout(void *data) {
    disconnect(data);
    return 0;
}

static bool authenticate(struct bridge *bridge) {
    bool wants_proof = bridge->received[0] == '!';
    unsigned int mismatch = 0;
    for (size_t i = 0; i < TW_TOKEN_SIZE; ++i)
        mismatch |= bridge->received[i + wants_proof] ^ (unsigned char)bridge->token[i];
    if (mismatch)
        return false;

    bridge->authenticated = true;
    bridge->send_server_proof = wants_proof;
    wl_event_source_timer_update(bridge->auth_timer, 0);
    bridge_present(bridge);
    return true;
}

static void dispatch_input(struct bridge *bridge) {
    struct tw_message message;
    memcpy(&message, bridge->received, sizeof(message));
    uint32_t type = ntohl(message.type);
    int a = (int32_t)ntohl(message.a);
    int b = (int32_t)ntohl(message.b);
    int c = (int32_t)ntohl(message.c);
    if (type == TW_RESIZE) {
        if (bridge->native_output || (a <= TW_LEGACY_WIDTH && b <= TW_LEGACY_HEIGHT))
            resize_output(bridge->server, a, b);
    } else if (type == TW_GET_OUTPUT_LIMITS && !bridge->native_output) {
        bridge->native_output = true;
        bridge->output_limits_pending = true;
        bridge->frame_pending |= bridge->server->width > TW_LEGACY_WIDTH ||
                                 bridge->server->height > TW_LEGACY_HEIGHT;
        prepare_output(bridge);
    } else if (type == TW_ENABLE_CURSOR && !bridge->cursor_enabled) {
        bridge->cursor_enabled = true;
        bridge_cursor_changed(bridge, true);
    } else
        seat_input(bridge->server->seat, type, a, b, c);
}

static bool read_peer(struct bridge *bridge) {
    for (int count = 0; count < 128; ++count) {
        size_t length = sizeof(struct tw_message);
        if (!bridge->authenticated)
            length = TW_TOKEN_SIZE + (bridge->received_size > 0 && bridge->received[0] == '!');
        ssize_t received = recv(bridge->peer, bridge->received + bridge->received_size,
                                length - bridge->received_size, 0);
        if (received == 0)
            return false;
        if (received < 0) {
            if (errno == EINTR)
                continue;
            return errno == EAGAIN || errno == EWOULDBLOCK;
        }

        bridge->received_size += (size_t)received;
        if (!bridge->authenticated && bridge->received[0] == '!')
            length = TW_TOKEN_SIZE + 1;
        if (bridge->received_size != length)
            continue;

        bridge->received_size = 0;
        if (bridge->authenticated)
            dispatch_input(bridge);
        else if (!authenticate(bridge))
            return false;
    }
    return true;
}

static bool write_peer(struct bridge *bridge) {
    ssize_t sent = send(bridge->peer, bridge->frame + bridge->frame_offset,
                        bridge->frame_size - bridge->frame_offset, MSG_NOSIGNAL);
    if (sent < 0)
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;

    bridge->frame_offset += (size_t)sent;
    if (bridge->frame_offset == bridge->frame_size) {
        bridge->frame_offset = 0;
        bridge->frame_size = 0;
        wl_event_source_fd_update(bridge->peer_event, WL_EVENT_READABLE);
        prepare_output(bridge);
    }
    return true;
}

static int peer_ready(int fd, uint32_t mask, void *data) {
    (void)fd;
    struct bridge *bridge = data;
    if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR) ||
        ((mask & WL_EVENT_READABLE) && !read_peer(bridge)) ||
        ((mask & WL_EVENT_WRITABLE) && bridge->frame_size && !write_peer(bridge)))
        disconnect(bridge);
    return 0;
}

static int accept_peer(int fd, uint32_t mask, void *data) {
    (void)mask;
    struct bridge *bridge = data;
    int peer = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (peer < 0)
        return 0;
    if (!bridge->published || bridge->peer >= 0) {
        close(peer);
        return 0;
    }

    bridge->peer = peer;
    bridge->peer_event = wl_event_loop_add_fd(bridge->server->loop, peer,
                                             WL_EVENT_READABLE, peer_ready, bridge);
    if (bridge->peer_event)
        wl_event_source_timer_update(bridge->auth_timer, 3000);
    else
        disconnect(bridge);
    return 0;
}

bool generate_token(char token[TW_TOKEN_SIZE + 1]) {
    unsigned char entropy[TW_TOKEN_SIZE / 2];
    FILE *random = fopen("/dev/urandom", "re");
    if (!random)
        return false;

    size_t count = fread(entropy, 1, sizeof(entropy), random);
    fclose(random);
    if (count != sizeof(entropy))
        return false;

    for (size_t i = 0; i < sizeof(entropy); ++i)
        snprintf(token + i * 2, 3, "%02x", entropy[i]);
    return true;
}

struct bridge *bridge_create(struct server *server) {
    struct bridge *bridge = calloc(1, sizeof(*bridge));
    if (!bridge)
        return NULL;

    bridge->server = server;
    bridge->peer = -1;
    bridge->listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    bridge->frame_capacity = TW_TOKEN_SIZE + 3 * sizeof(uint32_t) + TW_LEGACY_WIDTH * TW_LEGACY_HEIGHT * 4;
    bridge->frame = malloc(bridge->frame_capacity);
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t size = sizeof(address);
    if (bridge->listener < 0 || !bridge->frame || !generate_token(bridge->token) ||
        !generate_token(bridge->server_proof) ||
        bind(bridge->listener, (struct sockaddr *)&address, size) < 0 ||
        listen(bridge->listener, 4) < 0 ||
        getsockname(bridge->listener, (struct sockaddr *)&address, &size) < 0)
        goto failure;

    bridge->auth_timer = wl_event_loop_add_timer(server->loop, auth_timeout, bridge);
    bridge->listener_event = wl_event_loop_add_fd(server->loop, bridge->listener, WL_EVENT_READABLE,
                                                  accept_peer, bridge);
    if (!bridge->auth_timer || !bridge->listener_event)
        goto failure;

    bridge->port = ntohs(address.sin_port);
    if (!server->embedded)
        bridge->discovery = android_watch_sessions(server->loop, bridge);
    return bridge;

failure:
    bridge_destroy(bridge);
    return NULL;
}

void bridge_publish(struct bridge *bridge) {
    bridge->published = true;
    if (bridge->server->embedded)
        printf("Server proof: %s\n", bridge->server_proof);
    printf("Connection code: %u:%s\n", bridge->port, bridge->token);
    fflush(stdout);
    bridge_announce_session(bridge);
}

void bridge_announce_session(struct bridge *bridge) {
    uint32_t now = monotonic_ms();
    if (bridge->server->embedded || !bridge->published || bridge->authenticated ||
        (bridge->announced && now - bridge->last_announcement < 1000))
        return;

    bridge->announced = true;
    bridge->last_announcement = now;
    char endpoint[6 + TW_TOKEN_SIZE + 1];
    snprintf(endpoint, sizeof(endpoint), "%u:%s", bridge->port, bridge->token);
    android_announce_session(endpoint, bridge->server_proof);
}

void bridge_destroy(struct bridge *bridge) {
    if (!bridge)
        return;

    android_stop_watching(bridge->discovery);
    disconnect(bridge);
    if (bridge->auth_timer)
        wl_event_source_remove(bridge->auth_timer);
    if (bridge->listener_event)
        wl_event_source_remove(bridge->listener_event);
    if (bridge->listener >= 0)
        close(bridge->listener);
    free(bridge->frame);
    free(bridge);
}

static uint32_t sample(const struct surface *surface, int x, int y) {
    int sx = x;
    int sy = y;
    switch (surface->transform % 4) {
    case 1: sx = y; sy = surface->height - 1 - x; break;
    case 2: sx = surface->width - 1 - x; sy = surface->height - 1 - y; break;
    case 3: sx = surface->width - 1 - y; sy = x; break;
    }
    if (surface->transform >= WL_OUTPUT_TRANSFORM_FLIPPED)
        sx = surface->width - 1 - sx;
    return surface->pixels[(size_t)sy * surface->width + sx];
}

static void paint_pixels(struct server *server, unsigned char *pixels, int frame_width, int frame_height) {
    struct surface *surface = server->active;
    int left = 0, top = 0, width = 0, height = 0;
    if (surface)
        surface_bounds(surface, &left, &top, &width, &height);

    // A legacy APK can reconnect to a session left at a larger resolution.
    int columns[TW_MAX_WIDTH];
    for (int column = 0; column < frame_width; ++column)
        columns[column] = column * server->width / frame_width;

    for (int row = 0; row < frame_height; ++row) {
        int y = row * server->height / frame_height;
        for (int column = 0; column < frame_width; ++column) {
            int x = columns[column];
            uint32_t color = 0x10171a;
            if (x >= left && x < left + width && y >= top && y < top + height)
                color = sample(surface, (x - left) * surface->scale, (y - top) * surface->scale);
            *pixels++ = (unsigned char)(color >> 16);
            *pixels++ = (unsigned char)(color >> 8);
            *pixels++ = (unsigned char)color;
            *pixels++ = 255;
        }
    }
}

static const char default_cursor[][17] = {
    "X",
    "XX",
    "X.X",
    "X..X",
    "X...X",
    "X....X",
    "X.....X",
    "X......X",
    "X.......X",
    "X........X",
    "X.........X",
    "X..........X",
    "X...........X",
    "X........XXXXX",
    "X....X...X",
    "X...XX...X",
    "X..X  X...X",
    "X.X   X...X",
    "XX     X...X",
    "       X...X",
    "        XXX",
};

static void append_cursor_image(struct bridge *bridge, struct cursor_state cursor) {
    const struct surface *surface = cursor.surface;
    int width = 0, height = 0;
    int hot_x = 0, hot_y = 0;
    bool use_surface = false;
    if (!cursor.hidden && surface && surface->pixels) {
        bool rotated = surface->transform % 2 != 0;
        width = (rotated ? surface->height : surface->width) / surface->scale;
        height = (rotated ? surface->width : surface->height) / surface->scale;
        use_surface = width > 0 && width <= TW_CURSOR_MAX_SIZE && height > 0 && height <= TW_CURSOR_MAX_SIZE;
        if (use_surface) {
            hot_x = cursor.hot_x;
            hot_y = cursor.hot_y;
        }
    }
    if (!cursor.hidden && !use_surface) {
        width = sizeof(default_cursor[0]) - 1;
        height = sizeof(default_cursor) / sizeof(default_cursor[0]);
    }

    uint32_t geometry[] = { htonl((uint32_t)width), htonl((uint32_t)height),
                            htonl((uint32_t)hot_x), htonl((uint32_t)hot_y) };
    memcpy(bridge->frame + bridge->frame_size, geometry, sizeof(geometry));
    bridge->frame_size += sizeof(geometry);
    unsigned char *output = bridge->frame + bridge->frame_size;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uint32_t color;
            if (use_surface) {
                color = sample(surface, x * surface->scale, y * surface->scale);
                if (!surface->has_alpha)
                    color |= 0xff000000;
            } else {
                char point = default_cursor[y][x];
                color = point == 'X' ? 0xff15191b : point == '.' ? 0xfff4f7fa : 0;
            }
            *output++ = (unsigned char)(color >> 16);
            *output++ = (unsigned char)(color >> 8);
            *output++ = (unsigned char)color;
            *output++ = (unsigned char)(color >> 24);
        }
    }
    bridge->frame_size += (size_t)width * height * 4;
}

static void prepare_cursor(struct bridge *bridge) {
    struct cursor_state cursor = seat_cursor_state(bridge->server->seat);
    uint32_t header[] = { htonl(TW_CURSOR), htonl((uint32_t)cursor.x), htonl((uint32_t)cursor.y) };
    memcpy(bridge->frame, header, sizeof(header));
    bridge->frame_size = sizeof(header);
    if (bridge->cursor_image_pending) {
        append_cursor_image(bridge, cursor);
    } else {
        uint32_t unchanged[] = { htonl(TW_CURSOR_KEEP_IMAGE), 0, 0, 0 };
        memcpy(bridge->frame + bridge->frame_size, unchanged, sizeof(unchanged));
        bridge->frame_size += sizeof(unchanged);
    }
    bridge->cursor_pending = bridge->cursor_image_pending = false;
}

static void get_frame_size(struct bridge *bridge, int *width, int *height) {
    *width = bridge->server->width;
    *height = bridge->server->height;
    if (bridge->native_output || (*width <= TW_LEGACY_WIDTH && *height <= TW_LEGACY_HEIGHT))
        return;

    double width_limit = (double)TW_LEGACY_WIDTH / *width;
    double height_limit = (double)TW_LEGACY_HEIGHT / *height;
    double scale = width_limit < height_limit ? width_limit : height_limit;
    *width = (int)(*width * scale + 0.5);
    *height = (int)(*height * scale + 0.5);
    if (*width < 160)
        *width = 160;
    if (*height < 120)
        *height = 120;
}

static void prepare_frame(struct bridge *bridge) {
    int width, height;
    get_frame_size(bridge, &width, &height);
    uint32_t header[] = { htonl(TW_FRAME), htonl((uint32_t)width), htonl((uint32_t)height) };
    size_t proof_size = bridge->send_server_proof ? TW_TOKEN_SIZE : 0;
    size_t size = proof_size + sizeof(header) + (size_t)width * height * 4;
    if (size > bridge->frame_capacity) {
        unsigned char *frame = realloc(bridge->frame, size);
        if (!frame) {
            fputs("Could not allocate the Android display frame.\n", stderr);
            disconnect(bridge);
            return;
        }
        bridge->frame = frame;
        bridge->frame_capacity = size;
    }

    if (proof_size)
        memcpy(bridge->frame, bridge->server_proof, proof_size);
    bridge->send_server_proof = false;
    memcpy(bridge->frame + proof_size, header, sizeof(header));
    paint_pixels(bridge->server, bridge->frame + proof_size + sizeof(header), width, height);
    bridge->frame_size = size;
    bridge->frame_pending = false;
}

static void prepare_output_limits(struct bridge *bridge) {
    uint32_t packet[] = { htonl(TW_OUTPUT_LIMITS), htonl(TW_MAX_WIDTH),
                            htonl(TW_MAX_HEIGHT), htonl(TW_MAX_PIXELS) };
    memcpy(bridge->frame, packet, sizeof(packet));
    bridge->frame_size = sizeof(packet);
    bridge->output_limits_pending = false;
}

static void prepare_output(struct bridge *bridge) {
    if (!bridge->authenticated || bridge->frame_size)
        return;

    if (bridge->output_limits_pending) {
        prepare_output_limits(bridge);
    } else if (bridge->cursor_pending && (!bridge->last_was_cursor || !bridge->frame_pending)) {
        prepare_cursor(bridge);
        bridge->last_was_cursor = true;
    } else if (bridge->frame_pending) {
        prepare_frame(bridge);
        bridge->last_was_cursor = false;
    }
    if (bridge->frame_size)
        wl_event_source_fd_update(bridge->peer_event, WL_EVENT_READABLE | WL_EVENT_WRITABLE);
}

void bridge_cursor_changed(struct bridge *bridge, bool image_changed) {
    if (!bridge || !bridge->cursor_enabled)
        return;

    bridge->cursor_pending = true;
    bridge->cursor_image_pending |= image_changed;
    prepare_output(bridge);
}

void bridge_present(struct bridge *bridge) {
    if (!bridge || !bridge->authenticated)
        return;
    bridge->frame_pending = true;
    prepare_output(bridge);
}
