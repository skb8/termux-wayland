#ifndef TW_XWAYLAND_H
#define TW_XWAYLAND_H

#include <stdbool.h>

struct server;
struct xwayland;

struct xwayland *xwayland_start(struct server *server, const char *socket, unsigned int number);
bool xwayland_running(const struct xwayland *xwayland);
void xwayland_destroy(struct xwayland *xwayland);

#endif
