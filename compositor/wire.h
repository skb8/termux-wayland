#ifndef TW_WIRE_H
#define TW_WIRE_H

#include <stdint.h>

#define TW_TOKEN_SIZE 32
#define TW_DISCOVERY_PORT 24651
#define TW_DISCOVERY_REQUEST "TW1?"
#define TW_FRAME 1
#define TW_CURSOR 2
#define TW_OUTPUT_LIMITS 3
#define TW_CURSOR_MAX_SIZE 256
#define TW_CURSOR_KEEP_IMAGE UINT32_MAX
#define TW_LEGACY_WIDTH 1280
#define TW_LEGACY_HEIGHT 960
#define TW_MAX_WIDTH 4096
#define TW_MAX_HEIGHT 4096
#define TW_MAX_PIXELS (3840 * 2160)
#define TW_COORD_MAX 65535

enum tw_input {
    TW_RESIZE = 1,
    TW_POINTER_MOVE,
    TW_POINTER_BUTTON,
    TW_POINTER_SCROLL,
    TW_TOUCH_DOWN,
    TW_TOUCH_MOVE,
    TW_TOUCH_UP,
    TW_TOUCH_CANCEL,
    TW_KEY,
    TW_RESET_INPUT,
    TW_TEXT_KEY,
    TW_ENABLE_CURSOR,
    TW_GET_OUTPUT_LIMITS,
    TW_TEXT_UNICODE
};

struct tw_message {
    uint32_t type;
    uint32_t a;
    uint32_t b;
    uint32_t c;
};

#endif
