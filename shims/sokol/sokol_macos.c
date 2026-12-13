/*
 * sokol_macos.c - macOS backend for Cosmopolitan sokol.
 *
 * Real implementation: NSApplication/NSWindow/NSOpenGLView driven from pure
 * C through the Objective-C runtime (shims/macos/objc_runtime.c), because
 * cosmocc cannot compile Objective-C. Every message is sent through the
 * method's real prototype (typed cast of objc_msgSend), never the variadic
 * form, so struct arguments (NSRect) and floating-point returns follow the
 * platform ABI on both x86_64 and arm64.
 *
 * sokol_gfx lives in sokol_macos_gfx.c (GLCORE implementation under the
 * macos_ prefix); gl* symbols are forwarded by shims/linux/gl.c, which loads
 * the OpenGL framework on macOS.
 *
 * The event loop is a manual pump (nextEventMatchingMask:) rather than
 * [NSApplication run], matching sokol_app's callback model: init_cb once,
 * then per frame: drain events -> event_cb, frame_cb, flushBuffer.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define SOKOL_APP_INCLUDED
#define SOKOL_GFX_INCLUDED
#include "sokol_macos.h"
#undef SOKOL_APP_INCLUDED
#undef SOKOL_GFX_INCLUDED
#include <sokol_app.h>
#include <sokol_gfx.h>

#include "objc_runtime.h"

/* Typed objc_msgSend prototypes. */
typedef id     (*msg_id_t)(id, SEL);
typedef id     (*msg_id_id_t)(id, SEL, id);
typedef id     (*msg_id_ptr_t)(id, SEL, const void*);
typedef void   (*msg_void_t)(id, SEL);
typedef void   (*msg_void_id_t)(id, SEL, id);
typedef void   (*msg_void_bool_t)(id, SEL, BOOL);
typedef void   (*msg_void_i64_t)(id, SEL, int64_t);
typedef BOOL   (*msg_bool_t)(id, SEL);
typedef double (*msg_double_t)(id, SEL);
typedef NSPoint (*msg_point_t)(id, SEL);
typedef NSRect  (*msg_rect_t)(id, SEL);
typedef uint64_t (*msg_u64_t)(id, SEL);
typedef unsigned short (*msg_u16_t)(id, SEL);
typedef id (*msg_init_window_t)(id, SEL, NSRect, uint64_t, uint64_t, BOOL);
typedef id (*msg_init_view_t)(id, SEL, NSRect, id);
typedef id (*msg_next_event_t)(id, SEL, uint64_t, id, id, BOOL);
typedef void (*msg_set_values_t)(id, SEL, const int32_t*, int64_t);
typedef BOOL (*msg_bool_id_id_t)(id, SEL, id, id);

#define MSG(type) ((type)objc_msgSend_fn)
/* x86_64 needs objc_msgSend_stret for >16-byte struct returns (NSRect)
   and objc_msgSend_fpret for floating-point returns; on arm64 the
   runtime wrapper aliases both to objc_msgSend. */
#define MSG_STRET(type) ((type)objc_msgSend_stret_fn)
#define MSG_FPRET(type) ((type)objc_msgSend_fpret_fn)
#define MSG0(obj, sel)      MSG(msg_id_t)((id)(obj), objc_sel(sel))
#define MSGV(obj, sel)      MSG(msg_void_t)((id)(obj), objc_sel(sel))

static sapp_desc _desc;
static bool _valid = false;
static bool _quit_requested = false;
static bool _quit = false;
static bool _event_consumed = false;
static uint64_t _frame_count = 0;
static double _frame_duration = 0.0;
static int _width = 800, _height = 600;          /* framebuffer pixels */
static float _dpi_scale = 1.0f;
static float _mouse_x = 0, _mouse_y = 0;
static bool _mouse_shown = true;
static bool _mouse_locked = false;
static sapp_mouse_cursor _cursor = SAPP_MOUSECURSOR_DEFAULT;
static uint64_t _prev_modifier_flags = 0;
static id _app = NULL, _window = NULL, _view = NULL, _glctx = NULL;
static char _clipboard[8192];

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static uint32_t modifiers_from_flags(uint64_t flags) {
    uint32_t m = 0;
    if (flags & NSEventModifierFlagShift)   m |= SAPP_MODIFIER_SHIFT;
    if (flags & NSEventModifierFlagControl) m |= SAPP_MODIFIER_CTRL;
    if (flags & NSEventModifierFlagOption)  m |= SAPP_MODIFIER_ALT;
    if (flags & NSEventModifierFlagCommand) m |= SAPP_MODIFIER_SUPER;
    return m;
}

/* macOS virtual keycodes -> sapp_keycode (US layout positions). */
static sapp_keycode translate_key(unsigned short kc) {
    switch (kc) {
        case 0x00: return SAPP_KEYCODE_A; case 0x01: return SAPP_KEYCODE_S;
        case 0x02: return SAPP_KEYCODE_D; case 0x03: return SAPP_KEYCODE_F;
        case 0x04: return SAPP_KEYCODE_H; case 0x05: return SAPP_KEYCODE_G;
        case 0x06: return SAPP_KEYCODE_Z; case 0x07: return SAPP_KEYCODE_X;
        case 0x08: return SAPP_KEYCODE_C; case 0x09: return SAPP_KEYCODE_V;
        case 0x0B: return SAPP_KEYCODE_B; case 0x0C: return SAPP_KEYCODE_Q;
        case 0x0D: return SAPP_KEYCODE_W; case 0x0E: return SAPP_KEYCODE_E;
        case 0x0F: return SAPP_KEYCODE_R; case 0x10: return SAPP_KEYCODE_Y;
        case 0x11: return SAPP_KEYCODE_T;
        case 0x12: return SAPP_KEYCODE_1; case 0x13: return SAPP_KEYCODE_2;
        case 0x14: return SAPP_KEYCODE_3; case 0x15: return SAPP_KEYCODE_4;
        case 0x16: return SAPP_KEYCODE_6; case 0x17: return SAPP_KEYCODE_5;
        case 0x18: return SAPP_KEYCODE_EQUAL; case 0x19: return SAPP_KEYCODE_9;
        case 0x1A: return SAPP_KEYCODE_7; case 0x1B: return SAPP_KEYCODE_MINUS;
        case 0x1C: return SAPP_KEYCODE_8; case 0x1D: return SAPP_KEYCODE_0;
        case 0x1E: return SAPP_KEYCODE_RIGHT_BRACKET;
        case 0x1F: return SAPP_KEYCODE_O; case 0x20: return SAPP_KEYCODE_U;
        case 0x21: return SAPP_KEYCODE_LEFT_BRACKET;
        case 0x22: return SAPP_KEYCODE_I; case 0x23: return SAPP_KEYCODE_P;
        case 0x24: return SAPP_KEYCODE_ENTER; case 0x25: return SAPP_KEYCODE_L;
        case 0x26: return SAPP_KEYCODE_J; case 0x27: return SAPP_KEYCODE_APOSTROPHE;
        case 0x28: return SAPP_KEYCODE_K; case 0x29: return SAPP_KEYCODE_SEMICOLON;
        case 0x2A: return SAPP_KEYCODE_BACKSLASH;
        case 0x2B: return SAPP_KEYCODE_COMMA; case 0x2C: return SAPP_KEYCODE_SLASH;
        case 0x2D: return SAPP_KEYCODE_N; case 0x2E: return SAPP_KEYCODE_M;
        case 0x2F: return SAPP_KEYCODE_PERIOD;
        case 0x30: return SAPP_KEYCODE_TAB; case 0x31: return SAPP_KEYCODE_SPACE;
        case 0x32: return SAPP_KEYCODE_GRAVE_ACCENT;
        case 0x33: return SAPP_KEYCODE_BACKSPACE;
        case 0x35: return SAPP_KEYCODE_ESCAPE;
        case 0x37: return SAPP_KEYCODE_LEFT_SUPER;
        case 0x38: return SAPP_KEYCODE_LEFT_SHIFT;
        case 0x39: return SAPP_KEYCODE_CAPS_LOCK;
        case 0x3A: return SAPP_KEYCODE_LEFT_ALT;
        case 0x3B: return SAPP_KEYCODE_LEFT_CONTROL;
        case 0x3C: return SAPP_KEYCODE_RIGHT_SHIFT;
        case 0x3D: return SAPP_KEYCODE_RIGHT_ALT;
        case 0x3E: return SAPP_KEYCODE_RIGHT_CONTROL;
        case 0x40: return SAPP_KEYCODE_F17; case 0x41: return SAPP_KEYCODE_KP_DECIMAL;
        case 0x43: return SAPP_KEYCODE_KP_MULTIPLY;
        case 0x45: return SAPP_KEYCODE_KP_ADD;
        case 0x47: return SAPP_KEYCODE_NUM_LOCK;
        case 0x4B: return SAPP_KEYCODE_KP_DIVIDE;
        case 0x4C: return SAPP_KEYCODE_KP_ENTER;
        case 0x4E: return SAPP_KEYCODE_KP_SUBTRACT;
        case 0x4F: return SAPP_KEYCODE_F18;
        case 0x50: return SAPP_KEYCODE_F19;
        case 0x51: return SAPP_KEYCODE_KP_EQUAL;
        case 0x52: return SAPP_KEYCODE_KP_0; case 0x53: return SAPP_KEYCODE_KP_1;
        case 0x54: return SAPP_KEYCODE_KP_2; case 0x55: return SAPP_KEYCODE_KP_3;
        case 0x56: return SAPP_KEYCODE_KP_4; case 0x57: return SAPP_KEYCODE_KP_5;
        case 0x58: return SAPP_KEYCODE_KP_6; case 0x59: return SAPP_KEYCODE_KP_7;
        case 0x5B: return SAPP_KEYCODE_KP_8; case 0x5C: return SAPP_KEYCODE_KP_9;
        case 0x60: return SAPP_KEYCODE_F5; case 0x61: return SAPP_KEYCODE_F6;
        case 0x62: return SAPP_KEYCODE_F7; case 0x63: return SAPP_KEYCODE_F3;
        case 0x64: return SAPP_KEYCODE_F8; case 0x65: return SAPP_KEYCODE_F9;
        case 0x67: return SAPP_KEYCODE_F11;
        case 0x69: return SAPP_KEYCODE_F13; case 0x6A: return SAPP_KEYCODE_F16;
        case 0x6B: return SAPP_KEYCODE_F14; case 0x6D: return SAPP_KEYCODE_F10;
        case 0x6F: return SAPP_KEYCODE_F12; case 0x71: return SAPP_KEYCODE_F15;
        case 0x72: return SAPP_KEYCODE_INSERT;
        case 0x73: return SAPP_KEYCODE_HOME;
        case 0x74: return SAPP_KEYCODE_PAGE_UP;
        case 0x75: return SAPP_KEYCODE_DELETE;
        case 0x76: return SAPP_KEYCODE_F4;
        case 0x77: return SAPP_KEYCODE_END;
        case 0x78: return SAPP_KEYCODE_F2;
        case 0x79: return SAPP_KEYCODE_PAGE_DOWN;
        case 0x7A: return SAPP_KEYCODE_F1;
        case 0x7B: return SAPP_KEYCODE_LEFT;
        case 0x7C: return SAPP_KEYCODE_RIGHT;
        case 0x7D: return SAPP_KEYCODE_DOWN;
        case 0x7E: return SAPP_KEYCODE_UP;
        default: return SAPP_KEYCODE_INVALID;
    }
}

static void call_event(sapp_event* ev) {
    ev->frame_count = _frame_count;
    ev->mouse_x = _mouse_x;
    ev->mouse_y = _mouse_y;
    ev->window_width = (int)((float)_width / _dpi_scale);
    ev->window_height = (int)((float)_height / _dpi_scale);
    ev->framebuffer_width = _width;
    ev->framebuffer_height = _height;
    _event_consumed = false;
    if (_desc.event_userdata_cb) _desc.event_userdata_cb(ev, _desc.user_data);
    else if (_desc.event_cb) _desc.event_cb(ev);
}

static BOOL window_should_close(id self, SEL sel, id sender) {
    (void)self; (void)sel; (void)sender;
    _quit_requested = true;
    return 0; /* we decide in the pump, after QUIT_REQUESTED is delivered */
}

static void update_size(bool emit_event) {
    NSRect bounds = MSG_STRET(msg_rect_t)(_view, objc_sel("bounds"));
    double scale = _desc.high_dpi ? MSG_FPRET(msg_double_t)(_window, objc_sel("backingScaleFactor")) : 1.0;
    if (scale <= 0) scale = 1.0;
    _dpi_scale = (float)scale;
    int w = (int)(bounds.size.width * scale);
    int h = (int)(bounds.size.height * scale);
    if (w > 0 && h > 0 && (w != _width || h != _height)) {
        _width = w; _height = h;
        MSG(msg_void_t)(_glctx, objc_sel("update"));
        if (emit_event) {
            sapp_event ev = {0};
            ev.type = SAPP_EVENTTYPE_RESIZED;
            call_event(&ev);
        }
    }
}

static uint32_t utf8_first_codepoint(const char* s) {
    const unsigned char* u = (const unsigned char*)s;
    if (!u || !u[0]) return 0;
    if (u[0] < 0x80) return u[0];
    if ((u[0] & 0xE0) == 0xC0 && u[1]) return ((u[0] & 0x1F) << 6) | (u[1] & 0x3F);
    if ((u[0] & 0xF0) == 0xE0 && u[1] && u[2])
        return ((u[0] & 0x0F) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F);
    if ((u[0] & 0xF8) == 0xF0 && u[1] && u[2] && u[3])
        return ((u[0] & 0x07) << 18) | ((u[1] & 0x3F) << 12) |
               ((u[2] & 0x3F) << 6) | (u[3] & 0x3F);
    return 0;
}

static void dispatch_event(id nsev) {
    uint64_t type = MSG(msg_u64_t)(nsev, objc_sel("type"));
    uint64_t flags = MSG(msg_u64_t)(nsev, objc_sel("modifierFlags"));
    sapp_event ev = {0};
    ev.modifiers = modifiers_from_flags(flags);

    NSPoint loc = MSG(msg_point_t)(nsev, objc_sel("locationInWindow"));
    NSRect bounds = MSG_STRET(msg_rect_t)(_view, objc_sel("bounds"));
    float new_x = (float)(loc.x * _dpi_scale);
    float new_y = (float)((bounds.size.height - loc.y) * _dpi_scale);
    ev.mouse_dx = new_x - _mouse_x;
    ev.mouse_dy = new_y - _mouse_y;
    _mouse_x = new_x; _mouse_y = new_y;

    if ((type == NSEventTypeLeftMouseDown || type == NSEventTypeLeftMouseUp ||
         type == NSEventTypeRightMouseDown || type == NSEventTypeRightMouseUp) &&
        loc.y > bounds.size.height &&
        loc.x >= 0 && loc.x <= bounds.size.width) {
        /* Titlebar / window controls: AppKit must see these. */
        MSG(msg_void_id_t)(_app, objc_sel("sendEvent:"), nsev);
        return;
    }
    switch (type) {
        case NSEventTypeLeftMouseDown: case NSEventTypeRightMouseDown:
        case NSEventTypeOtherMouseDown:
            ev.type = SAPP_EVENTTYPE_MOUSE_DOWN;
            ev.mouse_button = (type == NSEventTypeLeftMouseDown) ? SAPP_MOUSEBUTTON_LEFT
                            : (type == NSEventTypeRightMouseDown) ? SAPP_MOUSEBUTTON_RIGHT
                            : SAPP_MOUSEBUTTON_MIDDLE;
            call_event(&ev);
            break;
        case NSEventTypeLeftMouseUp: case NSEventTypeRightMouseUp:
        case NSEventTypeOtherMouseUp:
            ev.type = SAPP_EVENTTYPE_MOUSE_UP;
            ev.mouse_button = (type == NSEventTypeLeftMouseUp) ? SAPP_MOUSEBUTTON_LEFT
                            : (type == NSEventTypeRightMouseUp) ? SAPP_MOUSEBUTTON_RIGHT
                            : SAPP_MOUSEBUTTON_MIDDLE;
            call_event(&ev);
            break;
        case NSEventTypeMouseMoved: case NSEventTypeLeftMouseDragged:
        case NSEventTypeRightMouseDragged: case NSEventTypeOtherMouseDragged:
            ev.type = SAPP_EVENTTYPE_MOUSE_MOVE;
            call_event(&ev);
            break;
        case NSEventTypeScrollWheel:
            ev.type = SAPP_EVENTTYPE_MOUSE_SCROLL;
            ev.scroll_x = (float)MSG_FPRET(msg_double_t)(nsev, objc_sel("scrollingDeltaX"));
            ev.scroll_y = (float)MSG_FPRET(msg_double_t)(nsev, objc_sel("scrollingDeltaY"));
            if (MSG(msg_bool_t)(nsev, objc_sel("hasPreciseScrollingDeltas"))) {
                ev.scroll_x *= 0.1f; ev.scroll_y *= 0.1f;
            }
            call_event(&ev);
            break;
        case NSEventTypeKeyDown: case NSEventTypeKeyUp: {
            ev.type = (type == NSEventTypeKeyDown) ? SAPP_EVENTTYPE_KEY_DOWN
                                                   : SAPP_EVENTTYPE_KEY_UP;
            ev.key_code = translate_key(MSG(msg_u16_t)(nsev, objc_sel("keyCode")));
            ev.key_repeat = MSG(msg_bool_t)(nsev, objc_sel("isARepeat")) != 0;
            call_event(&ev);
            if (type == NSEventTypeKeyDown && !(flags & NSEventModifierFlagCommand)) {
                id chars = MSG0(nsev, "characters");
                const char* utf8 = chars ? objc_cstring(chars) : NULL;
                uint32_t cp = utf8_first_codepoint(utf8);
                if (cp >= 32 && cp != 127 && !(cp >= 0xF700 && cp <= 0xF8FF)) {
                    sapp_event cev = {0};
                    cev.type = SAPP_EVENTTYPE_CHAR;
                    cev.char_code = cp;
                    cev.key_repeat = ev.key_repeat;
                    cev.modifiers = ev.modifiers;
                    call_event(&cev);
                }
            }
            break;
        }
        case NSEventTypeFlagsChanged: {
            /* Modifier transitions: report the changed modifier as a key. */
            uint64_t changed = flags ^ _prev_modifier_flags;
            _prev_modifier_flags = flags;
            struct { uint64_t flag; sapp_keycode key; } mods[] = {
                { NSEventModifierFlagShift, SAPP_KEYCODE_LEFT_SHIFT },
                { NSEventModifierFlagControl, SAPP_KEYCODE_LEFT_CONTROL },
                { NSEventModifierFlagOption, SAPP_KEYCODE_LEFT_ALT },
                { NSEventModifierFlagCommand, SAPP_KEYCODE_LEFT_SUPER },
                { NSEventModifierFlagCapsLock, SAPP_KEYCODE_CAPS_LOCK },
            };
            for (unsigned i = 0; i < sizeof(mods)/sizeof(mods[0]); i++) {
                if (changed & mods[i].flag) {
                    ev.type = (flags & mods[i].flag)
                        ? SAPP_EVENTTYPE_KEY_DOWN : SAPP_EVENTTYPE_KEY_UP;
                    ev.key_code = mods[i].key;
                    call_event(&ev);
                }
            }
            break;
        }
        default:
            /* Let AppKit handle anything we do not translate (menus, etc.). */
            MSG(msg_void_id_t)(_app, objc_sel("sendEvent:"), nsev);
            break;
    }
}

bool macos_sapp_isvalid(void) { return _valid; }
int macos_sapp_width(void) { return _width; }
float macos_sapp_widthf(void) { return (float)_width; }
int macos_sapp_height(void) { return _height; }
float macos_sapp_heightf(void) { return (float)_height; }
int macos_sapp_color_format(void) { return SG_PIXELFORMAT_RGBA8; }
int macos_sapp_depth_format(void) { return SG_PIXELFORMAT_DEPTH_STENCIL; }
int macos_sapp_sample_count(void) { return _desc.sample_count > 0 ? _desc.sample_count : 1; }
bool macos_sapp_high_dpi(void) { return _desc.high_dpi; }
float macos_sapp_dpi_scale(void) { return _dpi_scale; }
void macos_sapp_show_keyboard(bool show) { (void)show; }
bool macos_sapp_keyboard_shown(void) { return false; }
bool macos_sapp_is_fullscreen(void) {
    if (!_window) return false;
    uint64_t mask = MSG(msg_u64_t)(_window, objc_sel("styleMask"));
    return (mask & NSWindowStyleMaskFullScreen) != 0;
}
void macos_sapp_toggle_fullscreen(void) {
    if (_window)
        MSG(msg_void_id_t)(
            _window, objc_sel("toggleFullScreen:"), NULL);
}
void macos_sapp_show_mouse(bool show) {
    if (!_valid || show == _mouse_shown) return;
    _mouse_shown = show;
    MSGV(objc_class("NSCursor"), show ? "unhide" : "hide");
}
bool macos_sapp_mouse_shown(void) { return _mouse_shown; }
void macos_sapp_lock_mouse(bool lock) {
    _mouse_locked = lock;
    macos_sapp_show_mouse(!lock);
}
bool macos_sapp_mouse_locked(void) { return _mouse_locked; }
void macos_sapp_set_mouse_cursor(sapp_mouse_cursor cursor) {
    _cursor = cursor;
    if (!_valid) return;
    const char* sel = "arrowCursor";
    switch (cursor) {
        case SAPP_MOUSECURSOR_IBEAM: sel = "IBeamCursor"; break;
        case SAPP_MOUSECURSOR_CROSSHAIR: sel = "crosshairCursor"; break;
        case SAPP_MOUSECURSOR_POINTING_HAND: sel = "pointingHandCursor"; break;
        case SAPP_MOUSECURSOR_RESIZE_EW: sel = "resizeLeftRightCursor"; break;
        case SAPP_MOUSECURSOR_RESIZE_NS: sel = "resizeUpDownCursor"; break;
        case SAPP_MOUSECURSOR_RESIZE_NWSE: case SAPP_MOUSECURSOR_RESIZE_NESW:
            sel = "crosshairCursor"; break;
        case SAPP_MOUSECURSOR_NOT_ALLOWED: sel = "operationNotAllowedCursor"; break;
        default: break;
    }
    id c = MSG0(objc_class("NSCursor"), sel);
    if (c) MSGV(c, "set");
}
sapp_mouse_cursor macos_sapp_get_mouse_cursor(void) { return _cursor; }
void* macos_sapp_userdata(void) { return _desc.user_data; }
sapp_desc macos_sapp_query_desc(void) { return _desc; }
void macos_sapp_request_quit(void) { _quit_requested = true; }
void macos_sapp_cancel_quit(void) { _quit_requested = false; }
void macos_sapp_quit(void) { _quit = true; }
void macos_sapp_consume_event(void) { _event_consumed = true; }
uint64_t macos_sapp_frame_count(void) { return _frame_count; }
double macos_sapp_frame_duration(void) { return _frame_duration; }

void macos_sapp_set_clipboard_string(const char* str) {
    if (!_valid || !str) return;
    id pb = MSG0(objc_class("NSPasteboard"), "generalPasteboard");
    MSGV(pb, "clearContents");
    MSG(msg_bool_id_id_t)(
        pb, objc_sel("setString:forType:"), objc_nsstring(str),
        objc_nsstring("public.utf8-plain-text"));
}
const char* macos_sapp_get_clipboard_string(void) {
    _clipboard[0] = 0;
    if (!_valid) return _clipboard;
    id pb = MSG0(objc_class("NSPasteboard"), "generalPasteboard");
    id s = MSG(msg_id_id_t)(
        pb, objc_sel("stringForType:"), objc_nsstring("public.utf8-plain-text"));
    const char* utf8 = s ? objc_cstring(s) : NULL;
    if (utf8) {
        strncpy(_clipboard, utf8, sizeof(_clipboard) - 1);
        _clipboard[sizeof(_clipboard) - 1] = 0;
    }
    return _clipboard;
}
void macos_sapp_set_window_title(const char* str) {
    if (_window && str)
        MSG(msg_void_id_t)(
            _window, objc_sel("setTitle:"), objc_nsstring(str));
}
void macos_sapp_set_icon(const sapp_icon_desc* icon_desc) { (void)icon_desc; }
int macos_sapp_get_num_dropped_files(void) { return 0; }
const char* macos_sapp_get_dropped_file_path(int index) { (void)index; return ""; }
const void* macos_sapp_egl_get_display(void) { return NULL; }
const void* macos_sapp_egl_get_context(void) { return NULL; }
void macos_sapp_html5_ask_leave_site(bool ask) { (void)ask; }
uint32_t macos_sapp_html5_get_dropped_file_size(int index) { (void)index; return 0; }
void macos_sapp_html5_fetch_dropped_file(const sapp_html5_fetch_request* r) { (void)r; }
const void* macos_sapp_metal_get_device(void) { return NULL; }
const void* macos_sapp_metal_get_current_drawable(void) { return NULL; }
const void* macos_sapp_metal_get_depth_stencil_texture(void) { return NULL; }
const void* macos_sapp_metal_get_msaa_color_texture(void) { return NULL; }
const void* macos_sapp_macos_get_window(void) { return _window; }
const void* macos_sapp_ios_get_window(void) { return NULL; }
const void* macos_sapp_d3d11_get_device(void) { return NULL; }
const void* macos_sapp_d3d11_get_device_context(void) { return NULL; }
const void* macos_sapp_d3d11_get_swap_chain(void) { return NULL; }
const void* macos_sapp_d3d11_get_render_view(void) { return NULL; }
const void* macos_sapp_d3d11_get_resolve_view(void) { return NULL; }
const void* macos_sapp_d3d11_get_depth_stencil_view(void) { return NULL; }
const void* macos_sapp_win32_get_hwnd(void) { return NULL; }
const void* macos_sapp_wgpu_get_device(void) { return NULL; }
const void* macos_sapp_wgpu_get_render_view(void) { return NULL; }
const void* macos_sapp_wgpu_get_resolve_view(void) { return NULL; }
const void* macos_sapp_wgpu_get_depth_stencil_view(void) { return NULL; }
uint32_t macos_sapp_gl_get_framebuffer(void) { return 0; }
int macos_sapp_gl_get_major_version(void) { return 4; }
int macos_sapp_gl_get_minor_version(void) { return 1; }
const void* macos_sapp_android_get_native_activity(void) { return NULL; }

void macos_sapp_run(const sapp_desc* desc) {
    _desc = *desc;
    if (_desc.width <= 0) _desc.width = 800;
    if (_desc.height <= 0) _desc.height = 600;
    _width = _desc.width; _height = _desc.height;

    if (objc_init() != 0) {
        fprintf(stderr, "cosmo-sokol: failed to load Objective-C runtime\n");
        return;
    }
    if (!objc_load_framework("Cocoa") || !objc_load_framework("OpenGL")) {
        fprintf(stderr, "cosmo-sokol: failed to load Cocoa/OpenGL frameworks\n");
        return;
    }

    id pool = objc_alloc_init("NSAutoreleasePool");
    _app = MSG0(objc_class("NSApplication"), "sharedApplication");
    MSG(msg_void_i64_t)(
        _app, objc_sel("setActivationPolicy:"), 0 /* NSApplicationActivationPolicyRegular */);
    MSGV(_app, "finishLaunching");

    NSRect rect = {{0, 0}, {(double)_desc.width, (double)_desc.height}};
    uint64_t style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                     NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
    id window_alloc = MSG0(objc_class("NSWindow"), "alloc");
    _window = ((msg_init_window_t)objc_msgSend_fn)(
        window_alloc, objc_sel("initWithContentRect:styleMask:backing:defer:"),
        rect, style, NSBackingStoreBuffered, 0);
    if (!_window) {
        fprintf(stderr, "cosmo-sokol: failed to create NSWindow\n");
        return;
    }
    MSGV(_window, "center");
    macos_sapp_set_window_title(_desc.window_title ? _desc.window_title : "sokol");
    MSG(msg_void_bool_t)(
        _window, objc_sel("setAcceptsMouseMovedEvents:"), 1);

    Class delegate_cls = objc_create_class("CosmoSokolWindowDelegate", "NSObject");
    if (delegate_cls) {
        objc_add_method(delegate_cls, "windowShouldClose:",
                        (void*)window_should_close, "c@:@");
        id delegate = objc_alloc_init("CosmoSokolWindowDelegate");
        MSG(msg_void_id_t)(
            _window, objc_sel("setDelegate:"), delegate);
    }

    uint32_t attrs[] = {
        NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion4_1Core,
        NSOpenGLPFADoubleBuffer,
        NSOpenGLPFAColorSize, 24,
        NSOpenGLPFAAlphaSize, 8,
        NSOpenGLPFADepthSize, 24,
        NSOpenGLPFAStencilSize, 8,
        0, 0, 0, 0, 0
    };
    if (_desc.sample_count > 1) {
        attrs[11] = NSOpenGLPFASampleBuffers; attrs[12] = 1;
        attrs[13] = NSOpenGLPFASamples;
        attrs[14] = (uint32_t)_desc.sample_count;
    }
    id pf_alloc = MSG0(objc_class("NSOpenGLPixelFormat"), "alloc");
    id pixel_format = ((msg_id_ptr_t)objc_msgSend_fn)(
        pf_alloc, objc_sel("initWithAttributes:"), attrs);
    if (!pixel_format) {
        fprintf(stderr, "cosmo-sokol: failed to create NSOpenGLPixelFormat\n");
        return;
    }
    id view_alloc = MSG0(objc_class("NSOpenGLView"), "alloc");
    _view = ((msg_init_view_t)objc_msgSend_fn)(
        view_alloc, objc_sel("initWithFrame:pixelFormat:"), rect, pixel_format);
    if (!_view) {
        fprintf(stderr, "cosmo-sokol: failed to create NSOpenGLView\n");
        return;
    }
    if (_desc.high_dpi)
        MSG(msg_void_bool_t)(
            _view, objc_sel("setWantsBestResolutionOpenGLSurface:"), 1);
    MSG(msg_void_id_t)(
        _window, objc_sel("setContentView:"), _view);
    MSG(msg_void_id_t)(
        _window, objc_sel("makeFirstResponder:"), _view);
    MSG(msg_void_id_t)(
        _window, objc_sel("makeKeyAndOrderFront:"), NULL);
    MSG(msg_void_bool_t)(
        _app, objc_sel("activateIgnoringOtherApps:"), 1);

    _glctx = MSG0(_view, "openGLContext");
    MSGV(_glctx, "makeCurrentContext");
    int32_t swap_interval = _desc.swap_interval > 0 ? _desc.swap_interval : 1;
    MSG(msg_set_values_t)(
        _glctx, objc_sel("setValues:forParameter:"), &swap_interval,
        222 /* NSOpenGLContextParameterSwapInterval */);

    _valid = true;
    fprintf(stderr, "cosmo-sokol macos: window up %dx%d\n", _width, _height);
    update_size(false);

    fprintf(stderr, "cosmo-sokol macos: init cb\n");
    if (_desc.init_userdata_cb) _desc.init_userdata_cb(_desc.user_data);
    else if (_desc.init_cb) _desc.init_cb();

    fprintf(stderr, "cosmo-sokol macos: entering loop\n");
    id distant_past = MSG0(objc_class("NSDate"), "distantPast");
    id runloop_mode = objc_nsstring("kCFRunLoopDefaultMode");
    double last = now_seconds();

    while (!_quit) {
        id frame_pool = objc_alloc_init("NSAutoreleasePool");
        id nsev;
        int pumped = 0;
        while (pumped++ < 1000 && (nsev = MSG(msg_next_event_t)(
                    _app, objc_sel("nextEventMatchingMask:untilDate:inMode:dequeue:"),
                    UINT64_MAX, distant_past, runloop_mode, 1)) != NULL) {
            if (_frame_count < 3)
                fprintf(stderr, "cosmo-sokol macos: event %d\n", pumped);
            dispatch_event(nsev);
        }
        if (_frame_count < 3) fprintf(stderr, "cosmo-sokol macos: pumped, sizing\n");
        update_size(true);

        if (_quit_requested) {
            sapp_event ev = {0};
            ev.type = SAPP_EVENTTYPE_QUIT_REQUESTED;
            /* Sentinel: stays true unless the handler calls
               sapp_cancel_quit(), which clears it. */
            call_event(&ev);
            if (_quit_requested) {
                MSGV(frame_pool, "drain");
                break;
            }
        }

        double t = now_seconds();
        _frame_duration = t - last;
        last = t;
        if (_desc.frame_userdata_cb) _desc.frame_userdata_cb(_desc.user_data);
        else if (_desc.frame_cb) _desc.frame_cb();
        MSGV(_glctx, "flushBuffer");
        _frame_count++;
        if (_frame_count <= 3 || _frame_count % 20 == 0)
            fprintf(stderr, "cosmo-sokol macos: frame %llu\n",
                    (unsigned long long)_frame_count);
        MSGV(frame_pool, "drain");
    }

    if (_desc.cleanup_userdata_cb) _desc.cleanup_userdata_cb(_desc.user_data);
    else if (_desc.cleanup_cb) _desc.cleanup_cb();
    MSGV(_window, "close");
    _valid = false;
    MSGV(pool, "drain");
}
