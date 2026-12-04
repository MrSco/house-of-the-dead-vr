// The flat app's browser front end (docs/web.md): a canvas filling the page, drawn through WebGL 2 (OpenGL ES 3.0,
// the renderer every app shares) once per display refresh (requestAnimationFrame). The page (shell/app.js) loads the
// module, keeps the files folder in the browser's IndexedDB (/data), takes the player's ROM set before the first start,
// and runs what only JavaScript can: Web Audio, the microphone, the WebSockets online play travels on, rumble.
//  - The mouse is the gun (a light gun that is a mouse too: Sinden, GunCon 3, Gun4IR), Space or Enter give coins and
//    Start, Esc opens the menu, F11 full screen, T talks (push to talk); right button reloads.
//  - Touch: a tap on the picture shoots there, a second finger reloads, START / RELOAD / MENU beside it (flat_touch.c);
//    a phone's gyroscope aims (the GAME tab's Gyro aim), as the Android and iPhone apps do.
//  - Game pads (the Gamepad API's standard layout): either stick moves a sight, the right trigger or RB shoots, the
//    left trigger, LB or X / Square reloads, A / Cross or Start give coins and Start, Back / Select / Share opens the
//    menu; in the menu the D-pad or the left stick moves, A chooses, B goes back, the bumpers switch tabs. Rumble
//    through the pad's vibration actuator, a trigger's buzz where the browser has trigger rumble (Xbox pads), a
//    DualSense's adaptive triggers through WebHID once the player connects it (app.js).
//  - Online play begins and ends with the app starting again: here the page loads again, once its files are saved.
#include <emscripten.h>
#include <emscripten/html5.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "flat/flat.h"
#include "platform/gl.h"
#include "platform/platform.h"
#include "online.h"
#include "quest_options.h"
#include "net_sock_web.h"

#define LOGI(...) plat_log(PLAT_LOG_INFO, __VA_ARGS__)
#define LOGE(...) plat_log(PLAT_LOG_ERROR, __VA_ARGS__)
#define CANVAS "#canvas"

static struct {
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE gl;
    int w, h, hidden, restart, restarting, trigger, cursor_hidden, touch;
    double last;
    // touch: the finger that aims (its identifier), the one that reloads, and the button each other finger holds
    long aim_id, reload_id;
    int aim_down, reload_down;
    struct { long id; int button; } held[10];
} A = { .aim_id = -1, .reload_id = -1 };

// ---------------------------------------------------------------- flat.h's front-end calls
void flat_os_fullscreen(int on) {
    EM_ASM({ Module.hotdFullscreen($0); }, on);
}
int flat_os_touch(void) { return A.touch; }
void flat_os_quit(void) {}   // (no QUIT in a browser: the menu doesn't offer it)
static int crash_test(void *arg) {
    plat_sleep_until_ns(plat_now_ns() + (uint64_t)(uintptr_t)arg * 1000000000ull);
    LOGI("FLAT_CRASH_TEST: crashing on purpose");
    __builtin_trap();   // (a WebAssembly trap: address 8 is ordinary memory here)
    return 0;
}
void flat_os_crash_reports(const char *files, const int *opt) {
    (void)files;
    // (the page sends a report itself when the module dies, if the SYSTEM tab's Crash reports is on then: it reads
    // the setting from here, the module's memory, which outlives the module)
    EM_ASM({ Module.hotdCrashSetup($0); }, &opt[QOPT_CRASH_REPORTS]);
    // FLAT_CRASH_TEST=seconds (the page's ?crashtest=N, on localhost only): crash on purpose, as the other apps do
    const char *ct = getenv("FLAT_CRASH_TEST");
    if (ct && atoi(ct) > 0) plat_thread_start(crash_test, (void *)(uintptr_t)atoi(ct));
}
int flat_os_has_reports(void) { return 1; }
void flat_os_import_rom(void) {
    // the page's file picker (the menu's click is the user's gesture it needs); a set chosen is written into
    // /data/arcade, then the page saves it and loads again (web_restart)
    EM_ASM({ Module.hotdPickRom(); });
}
EMSCRIPTEN_KEEPALIVE void web_restart(void) { A.restart = 1; }
// the page went in or out of full screen by itself (Esc, the browser's own controls): the setting follows
EMSCRIPTEN_KEEPALIVE void web_fullscreen_changed(int on) { if (flat_opt_get(QOPT_FULLSCREEN) != on) flat_opt_set(QOPT_FULLSCREEN, on); }

// ---------------------------------------------------------------- game pads (the Gamepad API's standard layout)
enum { PADS = 8 };
enum { B_A, B_B, B_X, B_Y, B_LB, B_RB, B_LT, B_RT, B_BACK, B_START, B_LS, B_RS, B_UP, B_DOWN, B_LEFT, B_RIGHT, B_COUNT = 16 };
static struct {
    int used, dev, felt;
    float sx, sy;
    int on, fire, reload;
    int prev[B_COUNT];
} P[PADS];

static float dz(float v) { const float d = 0.2f; if (fabsf(v) < d) return 0; const float g = (fabsf(v) - d) / (1 - d); return (v < 0 ? -g : g) * g; }
static int pad_index_of(int dev) {
    for (int i = 0; i < PADS; i++) if (P[i].used && P[i].dev == dev) return i;
    return -1;
}
// the mouse or touch aims again: the sights of the pads that drive its player start in the middle next time
static void pads_pointer_moved(int dev) {
    for (int i = 0; i < PADS; i++)
        if (P[i].used && flat_dev_player(P[i].dev) == flat_dev_player(dev)) { P[i].on = 0; P[i].sx = -1; }
}
static void pads_frame(double dt) {
    if (emscripten_sample_gamepad_data() != EMSCRIPTEN_RESULT_SUCCESS) return;
    const int n = emscripten_get_num_gamepads();
    for (int i = 0; i < PADS; i++) {
        EmscriptenGamepadEvent g;
        const int live = i < n && emscripten_get_gamepad_status(i, &g) == EMSCRIPTEN_RESULT_SUCCESS && g.connected
                         && !strcmp(g.mapping, "standard");
        if (!live) {
            if (P[i].used) { flat_pad_detach(P[i].dev); P[i].used = 0; LOGI("pad %d: gone", i); }
            continue;
        }
        if (!P[i].used) {
            memset(&P[i], 0, sizeof P[i]);
            P[i].used = 1;
            P[i].sx = P[i].sy = -1;
            P[i].dev = flat_pad_attach();
            LOGI("pad %d: %s", i, g.id);
        }
        P[i].felt = EM_ASM_INT({ return Module.hotdPadFelt ? Module.hotdPadFelt($0) : 0; }, i);
        int cur[B_COUNT] = { 0 };
        for (int b = 0; b < B_COUNT && b < g.numButtons; b++) cur[b] = g.digitalButton[b] != 0;
        const float lx = g.numAxes > 1 ? (float)g.axis[0] : 0, ly = g.numAxes > 1 ? (float)g.axis[1] : 0;
        const float rx = g.numAxes > 3 ? (float)g.axis[2] : 0, ry = g.numAxes > 3 ? (float)g.axis[3] : 0;
        if (ly < -0.5f) cur[B_UP] = 1;
        if (ly > 0.5f) cur[B_DOWN] = 1;
        if (lx < -0.5f) cur[B_LEFT] = 1;
        if (lx > 0.5f) cur[B_RIGHT] = 1;
        int pressed[B_COUNT];
        for (int b = 0; b < B_COUNT; b++) pressed[b] = cur[b] && !P[i].prev[b];
        memcpy(P[i].prev, cur, sizeof cur);
        if (flat_menu_is_open()) {
            if (P[i].fire) flat_dev_trigger(P[i].dev, 0);
            if (P[i].reload) flat_dev_reload(P[i].dev, 0);
            P[i].fire = P[i].reload = 0;
            if (pressed[B_A]) flat_menu_key(FLAT_KEY_ENTER);
            if (pressed[B_B] || pressed[B_BACK]) flat_menu_key(FLAT_KEY_BACK);
            if (pressed[B_RB]) flat_menu_key(FLAT_KEY_TAB);
            if (pressed[B_LB]) flat_menu_key(FLAT_KEY_TAB_BACK);
            if (pressed[B_UP]) flat_menu_key(FLAT_KEY_UP);
            if (pressed[B_DOWN]) flat_menu_key(FLAT_KEY_DOWN);
            if (pressed[B_LEFT]) flat_menu_key(FLAT_KEY_LEFT);
            if (pressed[B_RIGHT]) flat_menu_key(FLAT_KEY_RIGHT);
            continue;
        }
        if (pressed[B_BACK]) { flat_menu_set_open(1); continue; }
        if (pressed[B_A] || pressed[B_START]) { flat_dev_start(P[i].dev, 1); flat_dev_start(P[i].dev, 0); }
        int vx, vy, vw, vh;
        flat_view_rect(&vx, &vy, &vw, &vh);
        if (vw <= 0) continue;
        if (P[i].sx < 0) { P[i].sx = vx + vw * 0.5f; P[i].sy = vy + vh * 0.5f; }
        const float mx = fabsf(dz(rx)) > fabsf(dz(lx)) ? dz(rx) : dz(lx), my = fabsf(dz(ry)) > fabsf(dz(ly)) ? dz(ry) : dz(ly);
        if (mx || my) {
            P[i].on = 1;
            P[i].sx += mx * vw * 2.0f * (float)dt;
            P[i].sy += my * vw * 2.0f * (float)dt;   // (y down)
        }
        if (P[i].felt && flat_opt_get(QOPT_GYRO)) {   // a DualSense's gyroscope (WebHID: app.js), as pad_win.c's
            const float gx = (float)EM_ASM_DOUBLE({ return Module.hotdPadGyro($0, 0); }, i);
            const float gy = (float)EM_ASM_DOUBLE({ return Module.hotdPadGyro($0, 1); }, i);
            if (fabsf(gx) > 0.01f || fabsf(gy) > 0.01f) {
                const float k = (float)vw / 0.7f * (float)flat_opt_get(QOPT_GYRO_SPEED) / 100.0f;
                P[i].sx -= gy * k * (float)dt;
                P[i].sy -= gx * k * (float)dt;
                P[i].on = 1;
            }
        }
        P[i].sx = fminf(fmaxf(P[i].sx, vx - vw * 0.05f), vx + vw * 1.05f);
        P[i].sy = fminf(fmaxf(P[i].sy, vy - vh * 0.05f), vy + vh * 1.05f);
        if (P[i].on) flat_dev_pointer(P[i].dev, (int)P[i].sx, (int)P[i].sy);
        // (a DualSense with its triggers' feel on counts past the snap or click: flat_trigger_at)
        const float rt = g.numButtons > B_RT ? (float)g.analogButton[B_RT] : 0, lt = g.numButtons > B_LT ? (float)g.analogButton[B_LT] : 0;
        const int fire = rt > flat_trigger_at(P[i].dev, 1, P[i].felt, P[i].fire) || cur[B_RB];
        const int rel = lt > flat_trigger_at(P[i].dev, 0, P[i].felt, P[i].reload) || cur[B_LB] || cur[B_X];
        if (fire != P[i].fire) { P[i].on = 1; flat_dev_pointer(P[i].dev, (int)P[i].sx, (int)P[i].sy); flat_dev_trigger(P[i].dev, fire); P[i].fire = fire; }
        if (rel != P[i].reload) { flat_dev_reload(P[i].dev, rel); P[i].reload = rel; }
    }
}

// flat.h's rumble: a pad's motors (the Gamepad API's vibration actuator), or a phone's while playing by touch
void flat_os_rumble(int dev, int what, float low, float high, int ms) {
    (void)what;
    if (dev == FLAT_DEV_TOUCH) { if (ms > 0) EM_ASM({ if (navigator.vibrate) navigator.vibrate($0); }, ms); return; }
    const int i = pad_index_of(dev);
    if (i >= 0) EM_ASM({ Module.hotdPadRumble($0, $1, $2, $3); }, i, low, high, ms);
}
void flat_os_trigger(int dev, int right, int mode, float amp, int ms) {
    const int i = pad_index_of(dev);
    if (i >= 0) EM_ASM({ Module.hotdPadTrigger($0, $1, $2, $3, $4); }, i, right, mode, amp, ms);
}

// ---------------------------------------------------------------- the mouse and the keys
static int px(double css) { return (int)lround(css * emscripten_get_device_pixel_ratio()); }
static void cursor_at(int x, int y) {
    const int hide = flat_pointer_in_view(x, y) && !flat_menu_is_open() && flat_opt_get(QOPT_CROSSHAIR);
    if (hide != A.cursor_hidden) { A.cursor_hidden = hide; EM_ASM({ Module.hotdCursor($0); }, hide); }
}
static EM_BOOL on_mouse(int type, const EmscriptenMouseEvent *e, void *ud) {
    (void)ud;
    const int x = px(e->clientX), y = px(e->clientY);
    const int left = (e->buttons & 1) != 0;
    if (type == EMSCRIPTEN_EVENT_MOUSEMOVE) {
        static int lx = -1, ly = -1;
        if (x != lx || y != ly) { lx = x; ly = y; pads_pointer_moved(FLAT_DEV_KBM); }
        cursor_at(x, y);
    }
    if (type == EMSCRIPTEN_EVENT_MOUSEDOWN && e->button == 2) { if (!flat_menu_is_open()) flat_dev_reload(FLAT_DEV_KBM, 1); return 1; }
    if (type == EMSCRIPTEN_EVENT_MOUSEUP && e->button == 2) { flat_dev_reload(FLAT_DEV_KBM, 0); return 1; }
    if (e->button != 0 && type != EMSCRIPTEN_EVENT_MOUSEMOVE) return 0;
    flat_menu_mouse(x, y, left);
    if (flat_menu_is_open()) { if (A.trigger) { A.trigger = 0; flat_dev_trigger(FLAT_DEV_KBM, 0); } return type != EMSCRIPTEN_EVENT_MOUSEMOVE; }
    flat_dev_pointer(FLAT_DEV_KBM, x, y);
    if (type != EMSCRIPTEN_EVENT_MOUSEMOVE && left != A.trigger) { A.trigger = left; flat_dev_trigger(FLAT_DEV_KBM, left); }
    return type != EMSCRIPTEN_EVENT_MOUSEMOVE;
}
static EM_BOOL on_key(int type, const EmscriptenKeyboardEvent *e, void *ud) {
    (void)ud;
    const int down = type == EMSCRIPTEN_EVENT_KEYDOWN, repeat = down && e->repeat;
    const char *c = e->code;
    if (e->ctrlKey || e->metaKey || e->altKey) return 0;   // (the browser's own shortcuts)
    if (!strcmp(c, "F11")) { if (down) flat_opt_set(QOPT_FULLSCREEN, !flat_opt_get(QOPT_FULLSCREEN)); return 1; }
    if (flat_menu_is_open()) {
        if (!down) return 1;
        if (!strcmp(c, "ArrowUp")) flat_menu_key(FLAT_KEY_UP);
        else if (!strcmp(c, "ArrowDown")) flat_menu_key(FLAT_KEY_DOWN);
        else if (!strcmp(c, "ArrowLeft")) flat_menu_key(FLAT_KEY_LEFT);
        else if (!strcmp(c, "ArrowRight")) flat_menu_key(FLAT_KEY_RIGHT);
        else if (!strcmp(c, "Enter") || !strcmp(c, "NumpadEnter") || !strcmp(c, "Space")) { if (!repeat) flat_menu_key(FLAT_KEY_ENTER); }
        else if (!strcmp(c, "Escape")) { if (!repeat) flat_menu_key(FLAT_KEY_BACK); }
        else if (!strcmp(c, "Tab")) flat_menu_key(e->shiftKey ? FLAT_KEY_TAB_BACK : FLAT_KEY_TAB);
        else return 0;
        return 1;
    }
    if (!strcmp(c, "Space") || !strcmp(c, "Enter") || !strcmp(c, "NumpadEnter")) { if (!repeat) flat_dev_start(FLAT_DEV_KBM, down); return 1; }
    if (!strcmp(c, "KeyT")) { online_talk_key(down != 0); return 1; }   // online, PUSH TO TALK
    if (!strcmp(c, "Escape")) { if (down && !repeat) flat_menu_set_open(1); return 1; }
    return 0;
}

// ---------------------------------------------------------------- touch
static void touch_button(int b, int down) {
    flat_touch_pressed(b, down);
    if (b == FLAT_BTN_START) flat_dev_start(FLAT_DEV_TOUCH, down);
    else if (b == FLAT_BTN_RELOAD) flat_dev_reload(FLAT_DEV_TOUCH, down);
    else if (b == FLAT_BTN_MENU && down) {   // (its finger then belongs to the menu: the button is let go here)
        flat_menu_set_open(1);
        flat_touch_pressed(b, 0);
        for (int i = 0; i < 10; i++) if (A.held[i].button == b) A.held[i].button = 0;
    }
}
static EM_BOOL on_touch(int type, const EmscriptenTouchEvent *e, void *ud) {
    (void)ud;
    if (!A.touch) { A.touch = 1; flat_touch_controls(1); }   // (a touch screen after all: its buttons and layout)
    pads_pointer_moved(FLAT_DEV_TOUCH);
    for (int k = 0; k < e->numTouches; k++) {
        const EmscriptenTouchPoint *t = &e->touches[k];
        if (!t->isChanged) continue;
        const int x = px(t->clientX), y = px(t->clientY);
        if (flat_menu_is_open()) {   // the menu: a finger points and clicks
            flat_menu_mouse(x, y, type == EMSCRIPTEN_EVENT_TOUCHSTART || type == EMSCRIPTEN_EVENT_TOUCHMOVE);
            if (A.aim_down) { flat_dev_trigger(FLAT_DEV_TOUCH, 0); A.aim_down = 0; }
            A.aim_id = -1;
            continue;
        }
        if (type == EMSCRIPTEN_EVENT_TOUCHSTART) {
            const int b = flat_touch_button(x, y);
            if (b) {
                for (int i = 0; i < 10; i++) if (!A.held[i].button) { A.held[i].id = t->identifier; A.held[i].button = b; break; }
                touch_button(b, 1);
            } else if (A.aim_id < 0) {   // the aiming finger: shoots where it touches (with gyro aim: at the sight)
                A.aim_id = t->identifier;
                if (!flat_gyro_on()) flat_dev_pointer(FLAT_DEV_TOUCH, x, y);
                flat_dev_trigger(FLAT_DEV_TOUCH, 1);
                A.aim_down = 1;
            } else if (!A.reload_down) {   // a second finger: reload
                A.reload_id = t->identifier;
                A.reload_down = 1;
                flat_dev_reload(FLAT_DEV_TOUCH, 1);
            }
        } else if (type == EMSCRIPTEN_EVENT_TOUCHMOVE) {
            if (t->identifier == A.aim_id && !flat_gyro_on()) flat_dev_pointer(FLAT_DEV_TOUCH, x, y);
        } else {   // end, cancel
            int was_button = 0;
            for (int i = 0; i < 10; i++)
                if (A.held[i].button && A.held[i].id == t->identifier) { touch_button(A.held[i].button, 0); A.held[i].button = 0; was_button = 1; }
            if (was_button) continue;
            if (t->identifier == A.reload_id && A.reload_down) { flat_dev_reload(FLAT_DEV_TOUCH, 0); A.reload_down = 0; A.reload_id = -1; }
            else if (t->identifier == A.aim_id) { if (A.aim_down) flat_dev_trigger(FLAT_DEV_TOUCH, 0); A.aim_down = 0; A.aim_id = -1; }
        }
    }
    return 1;
}

// ---------------------------------------------------------------- the page
EMSCRIPTEN_KEEPALIVE void web_visibility(int hidden) {
    A.hidden = hidden;
    if (hidden) flat_app_frame(1);   // (requestAnimationFrame stops in a hidden tab: the game pauses now, not online)
}
EMSCRIPTEN_KEEPALIVE void web_page_leaving(void) {
    flat_rumble_stop();
    online_quit();   // (the partner hears us go at once, else they wait out a timeout)
}

// invite links: ?join=CODE does the ONLINE tab's JOIN WITH CODE (which then starts the page again, in the room); a
// room hosted here shows its link (web_room_code: the code while hosting a lobby room, else "")
EMSCRIPTEN_KEEPALIVE void web_join_code(const char *code) {
    online_view v;
    online_get_view(&v);
    if (!v.state || v.state == OV_FAILED) online_join_code(code);
}
EMSCRIPTEN_KEEPALIVE const char *web_room_code(void) {
    static online_view v;
    online_get_view(&v);
    return v.host && !v.lan && v.state != OV_OFFLINE && v.state != OV_FAILED ? v.code : "";
}

static void frame(void) {
    if (A.restarting) return;
    if (A.restart || flat_app_restart_requested()) {   // online play begins or ends, a new ROM set: the page again
        A.restarting = 1;
        emscripten_cancel_main_loop();
        flat_app_quit();
        LOGI("starting again");
        EM_ASM({ Module.hotdReload(); });
        return;
    }
    const double now = emscripten_get_now() * 1e-3;
    const double dt = A.last ? fmin(now - A.last, 0.1) : 0;
    A.last = now;
    pads_frame(dt);
    if (flat_gyro_on()) {   // (the page listens to the phone's turning while Gyro aim is on)
        const double right = EM_ASM_DOUBLE({ return Module.hotdGyro(0); }), up = EM_ASM_DOUBLE({ return Module.hotdGyro(1); });
        flat_gyro((float)right, (float)up, dt);
    } else EM_ASM({ if (Module.hotdGyroOff) Module.hotdGyroOff(); });
    flat_app_frame(A.hidden);
    if (A.hidden) return;
    double cw = 0, ch = 0;
    emscripten_get_element_css_size(CANVAS, &cw, &ch);
    const int w = px(cw), h = px(ch);
    if (w != A.w || h != A.h) { A.w = w; A.h = h; emscripten_set_canvas_element_size(CANVAS, w, h); }
    if (w > 0 && h > 0) flat_draw(w, h, 0);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    static const char *files = "/data";   // (the page's IndexedDB: arcade/ with the ROM set, saves, settings)
    web_udp_set_bridge(EM_ASM_INT({ return Module.hotdBridgeUrl && Module.hotdBridgeUrl() ? 1 : 0; }));
    A.touch = EM_ASM_INT({ return Module.hotdTouchFirst ? (Module.hotdTouchFirst() ? 1 : 0) : 0; });
    online_set_platform("WEB");
    if (!flat_app_start(files)) {
        EM_ASM({ Module.hotdFatal("The game could not start. The page's console has the details."); });
        return 1;
    }
    EmscriptenWebGLContextAttributes at;
    emscripten_webgl_init_context_attributes(&at);
    at.majorVersion = 2; at.minorVersion = 0;
    at.alpha = 0; at.depth = 1; at.stencil = 0; at.antialias = 0;
    at.premultipliedAlpha = 0; at.preserveDrawingBuffer = 0;
    at.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;
    A.gl = emscripten_webgl_create_context(CANVAS, &at);
    if (A.gl <= 0 || emscripten_webgl_make_context_current(A.gl) != EMSCRIPTEN_RESULT_SUCCESS || !flat_gl_init()) {
        LOGE("no WebGL 2");
        EM_ASM({ Module.hotdFatal("This browser has no WebGL 2, which the game draws with."); });
        flat_app_quit();
        return 1;
    }
    if (A.touch) flat_touch_controls(1);
    emscripten_set_mousedown_callback(CANVAS, NULL, 1, on_mouse);
    emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 1, on_mouse);
    emscripten_set_mousemove_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 1, on_mouse);
    emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 1, on_key);
    emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, NULL, 1, on_key);
    emscripten_set_touchstart_callback(CANVAS, NULL, 1, on_touch);
    emscripten_set_touchmove_callback(CANVAS, NULL, 1, on_touch);
    emscripten_set_touchend_callback(CANVAS, NULL, 1, on_touch);
    emscripten_set_touchcancel_callback(CANVAS, NULL, 1, on_touch);
    if (flat_opt_get(QOPT_FULLSCREEN)) flat_opt_set(QOPT_FULLSCREEN, 0);   // (a page can't start full screen: F11 again)
    EM_ASM({ Module.hotdStarted(); });
    emscripten_set_main_loop(frame, 0, 0);
    return 0;
}
