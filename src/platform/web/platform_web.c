// platform.h in the browser (docs/web.md): what posix.c doesn't do. The log goes to the page (its console, and the
// last lines it keeps for a crash report); sound out and the microphone are rings in the module's shared memory that
// the page's AudioWorklet (src/flat/web/shell/audio-worklet.js) reads or writes on the browser's audio thread, each
// with a thread of ours on the other side: the game's fill() runs on one (keeping ~45 ms queued), voice.c's push() is
// fed from the other. Web Audio picks the rate (the AudioContext's own, 44.1 or 48 kHz): host_sdl.c resamples.
#include "../platform.h"
#include <emscripten.h>
#include <emscripten/threading.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- the log
void plat_vlog(int level, const char *fmt, va_list a) {
    char line[1024];
    vsnprintf(line, sizeof line, fmt, a);
    size_t n = strlen(line);
    while (n && line[n - 1] == '\n') line[--n] = 0;
    // (stderr: the page's printErr on the main thread, whichever thread logs; it keeps the last lines for a report)
    fprintf(stderr, "%s%s\n", level == PLAT_LOG_ERROR ? "E " : "", line);
}

// ---------------------------------------------------------------- a ring shared with the AudioWorklet
// int32 w, r (frames written and read, ever: the difference is what is queued), cap (frames), channels; then cap x
// channels int16 samples. The worklet reads it through the module's SharedArrayBuffer (Atomics on w and r).
typedef struct { _Atomic int32_t w, r; int32_t cap, channels; int16_t data[]; } WebRing;
static WebRing *ring_new(int cap, int channels) {
    WebRing *g = calloc(1, sizeof *g + (size_t)cap * channels * 2);
    if (g) { g->cap = cap; g->channels = channels; }
    return g;
}

// ---------------------------------------------------------------- sound out
static struct {
    WebRing *ring;
    plat_audio_fill fill;
    int rate;
    volatile int stop;
    plat_thread *pump;
} O;

static int out_pump(void *arg) {
    (void)arg;
    enum { CHUNK = 256 };
    int16_t buf[CHUNK * 2];
    WebRing *g = O.ring;
    const int target = O.rate * 45 / 1000;   // queued ahead of the worklet: ~45 ms
    while (!O.stop) {
        const int32_t w = atomic_load(&g->w), queued = w - atomic_load(&g->r);
        if (queued + CHUNK > target || queued + CHUNK > g->cap) { plat_sleep_until_ns(plat_now_ns() + 2000000ull); continue; }
        O.fill(buf, CHUNK, O.rate);
        for (int i = 0; i < CHUNK; i++) {
            const int at = (int)((uint32_t)(w + i) % (uint32_t)g->cap) * 2;
            g->data[at] = buf[i * 2];
            g->data[at + 1] = buf[i * 2 + 1];
        }
        atomic_store(&g->w, w + CHUNK);
    }
    return 0;
}

int plat_audio_open(int rate, plat_audio_fill fill, int *burst, char *err, int err_len) {
    (void)rate;   // (the AudioContext's own rate: the caller resamples)
    const int ctx_rate = MAIN_THREAD_EM_ASM_INT({ return Module.hotdAudioRate ? Module.hotdAudioRate() : 0; });
    if (ctx_rate <= 0) { snprintf(err, (size_t)err_len, "no Web Audio in this browser"); return 0; }
    O.rate = ctx_rate;
    O.fill = fill;
    O.stop = 0;
    O.ring = ring_new(ctx_rate / 4, 2);   // (a quarter of a second of room)
    if (!O.ring) { snprintf(err, (size_t)err_len, "no memory for the sound"); return 0; }
    O.pump = plat_thread_start(out_pump, NULL);
    if (!O.pump) { free(O.ring); O.ring = NULL; snprintf(err, (size_t)err_len, "no sound thread"); return 0; }
    MAIN_THREAD_EM_ASM({ Module.hotdAudioStart($0, $1); }, O.ring, O.ring->cap);
    if (burst) *burst = 256;
    plat_log(PLAT_LOG_INFO, "sound: Web Audio at %d Hz", ctx_rate);
    return 1;
}
void plat_audio_close(void) {
    if (!O.pump) return;
    MAIN_THREAD_EM_ASM({ Module.hotdAudioStop(); });
    O.stop = 1;
    plat_thread_join(O.pump);
    O.pump = NULL;
    free(O.ring);
    O.ring = NULL;
}
int plat_audio_lost(void) { return 0; }   // (the browser follows the output device itself)

// ---------------------------------------------------------------- the microphone (voice chat)
static struct {
    WebRing *ring;
    plat_mic_push push;
    int rate;
    volatile int stop;
    plat_thread *pump;
} I;

static int mic_pump(void *arg) {
    (void)arg;
    enum { CHUNK = 480 };
    int16_t buf[CHUNK];
    WebRing *g = I.ring;
    while (!I.stop) {
        const int32_t r = atomic_load(&g->r);
        int32_t have = atomic_load(&g->w) - r;
        if (have > g->cap) {   // (fell behind: the newest part only)
            atomic_store(&g->r, atomic_load(&g->w) - CHUNK);
            continue;
        }
        if (have < CHUNK) { plat_sleep_until_ns(plat_now_ns() + 3000000ull); continue; }
        for (int i = 0; i < CHUNK; i++) buf[i] = g->data[(uint32_t)(r + i) % (uint32_t)g->cap];
        atomic_store(&g->r, r + CHUNK);
        I.push(buf, CHUNK, I.rate);
    }
    return 0;
}

// 1 granted, 0 not yet (asked the first time: the browser's prompt), -1 refused
int plat_mic_permission(void) {
    const int s = MAIN_THREAD_EM_ASM_INT({ return Module.hotdMicPermission ? Module.hotdMicPermission() : 3; });
    return s == 2 ? 1 : s == 3 ? -1 : 0;
}
int plat_mic_open(int rate, plat_mic_push push) {
    (void)rate;
    if (I.pump) return 1;
    const int ctx_rate = MAIN_THREAD_EM_ASM_INT({ return Module.hotdAudioRate ? Module.hotdAudioRate() : 0; });
    if (ctx_rate <= 0) return 0;
    I.rate = ctx_rate;
    I.push = push;
    I.stop = 0;
    I.ring = ring_new(ctx_rate / 2, 1);
    if (!I.ring) return 0;
    if (!MAIN_THREAD_EM_ASM_INT({ return Module.hotdMicStart($0, $1) ? 1 : 0; }, I.ring, I.ring->cap)) {
        free(I.ring); I.ring = NULL;
        return 0;
    }
    I.pump = plat_thread_start(mic_pump, NULL);
    if (!I.pump) { MAIN_THREAD_EM_ASM({ Module.hotdMicStop(); }); free(I.ring); I.ring = NULL; return 0; }
    plat_log(PLAT_LOG_INFO, "voice: microphone at %d Hz", ctx_rate);
    return 1;
}
void plat_mic_close(void) {
    if (!I.pump) return;
    MAIN_THREAD_EM_ASM({ Module.hotdMicStop(); });
    I.stop = 1;
    plat_thread_join(I.pump);
    I.pump = NULL;
    free(I.ring);
    I.ring = NULL;
}
int plat_mic_failed(void) { return I.pump && MAIN_THREAD_EM_ASM_INT({ return Module.hotdMicFailed ? Module.hotdMicFailed() : 0; }); }
