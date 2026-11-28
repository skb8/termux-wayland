CC ?= cc
PKG_CONFIG ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner
PROTOCOLS_DIR ?= $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
XDG_SHELL := $(PROTOCOLS_DIR)/stable/xdg-shell/xdg-shell.xml
BUILD := build/compositor
WARNINGS := -std=c11 -Wall -Wextra -Werror
SERVER_PACKAGES := wayland-server xkbcommon
SERVER_SOURCES := compositor/main.c compositor/surface.c compositor/seat.c compositor/bridge.c
SERVER_HEADERS := compositor/server.h compositor/wire.h

.PHONY: all test clean
all: $(BUILD)/termux-wayland

$(BUILD):
	mkdir -p $@

$(BUILD)/xdg-shell-server.h: $(XDG_SHELL) | $(BUILD)
	$(WAYLAND_SCANNER) server-header $< $@

$(BUILD)/xdg-shell-client.h: $(XDG_SHELL) | $(BUILD)
	$(WAYLAND_SCANNER) client-header $< $@

$(BUILD)/xdg-shell.c: $(XDG_SHELL) | $(BUILD)
	$(WAYLAND_SCANNER) private-code $< $@

$(BUILD)/termux-wayland: $(SERVER_SOURCES) $(SERVER_HEADERS) $(BUILD)/xdg-shell-server.h $(BUILD)/xdg-shell.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -O2 -I$(BUILD) \
		$$($(PKG_CONFIG) --cflags $(SERVER_PACKAGES)) $(SERVER_SOURCES) $(BUILD)/xdg-shell.c \
		$(LDFLAGS) $$($(PKG_CONFIG) --libs $(SERVER_PACKAGES)) -o $@

$(BUILD)/smoke-client: tests/smoke-client.c $(BUILD)/xdg-shell-client.h $(BUILD)/xdg-shell.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARNINGS) -Wno-unused-parameter -I$(BUILD) \
		$$($(PKG_CONFIG) --cflags wayland-client) $< $(BUILD)/xdg-shell.c \
		$(LDFLAGS) $$($(PKG_CONFIG) --libs wayland-client) -o $@

test: $(BUILD)/termux-wayland $(BUILD)/smoke-client
	python3 tests/smoke.py $(BUILD)/termux-wayland $(BUILD)/smoke-client

clean:
	rm -rf $(BUILD)
