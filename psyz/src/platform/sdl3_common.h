// Shared SDL3 platform code. Only use via #include.
#ifndef SDL3_COMMON_H
#define SDL3_COMMON_H

#include <SDL3/SDL.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libetc.h>
#include <psyz.h>
#include <psyz/overlay.h>
#include <psyz/overlay_sdl3.h>
#include "../internal.h"
#ifdef __linux__
#include <sys/prctl.h>
#endif
#ifdef __SWITCH__
#include <unistd.h>
#endif
#include "../video_layout.h"
#ifdef PLATFORM_IOS
#include "../ios/ios_platform.h"
#endif

// HACK to avoid conflicting with RECT from windef.h
// It renames the libgpu RECT into PS1_RECT, ensuring the windef struct RECT
// does not conflict. The hack is applied to all platform for consistency.
#define RECT PS1_RECT
#include "libgpu.h"
#include "../draw.h"
#undef RECT

#define VSYNC_NTSC 59.94
#define VSYNC_PAL 50.0

// hooks the including renderer backend must implement
static bool PlatformBackend_SetDriverVsync(bool enable);
static void PlatformBackend_Present(void);
static void PlatformBackend_SkipPresent(void); // a VSync with no present
static void QuitPlatform(void);
bool InitPlatform(void);
#ifdef PLATFORM_WEB
void Psyz_WebWaitForNextFrame(void);
#endif

#ifndef PSYZ_TITLE
#define PSYZ_TITLE "PSY-Z"
#endif
static char window_title[0x100] = {PSYZ_TITLE};
STATIC_ASSERT(sizeof(PSYZ_TITLE) <= sizeof(window_title),
              "PSYZ_TITLE exceeds max allowed characters");

// shared window/platform state
static SDL_Window* sdl3_window = NULL;
static bool is_window_visible = false;
static bool is_platform_initialized = false;
static bool is_platform_init_successful = false;
static SDL_AtomicInt quit_requested = {0};
static SDL_AtomicInt app_in_background = {0};
static SDL_AtomicInt timing_reset_requested = {0};
static SDL_AtomicInt resume_audio_on_foreground = {0};
static bool app_event_watch_installed = false;
static bool debug_show_vram = false;
#ifndef PLATFORM_IOS
static bool is_fullscreen = false;
static int pending_fullscreen = -1; // Psyz_VideoSetFullscreen before the show
#endif
static bool present_linear = false; // Psyz_VideoSetLinearPresent
static bool skip_present = false;   // Psyz_VideoSkipPresent
int Psyz_Shader;                    // psyz/video.h
int Psyz_ShaderCurve = 100;         // psyz/video.h
int Psyz_Front1080;                 // psyz/video.h

#ifdef __SWITCH__
// The window is the whole screen: 1280x720 handheld, 1920x1080 docked.
// A 1280x960 window is squeezed into the screen and shows letterboxed.
static int DefaultFrontSize(bool height) {
    const SDL_DisplayMode* mode =
        SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
    if (!mode) {
        return height ? 720 : 1280;
    }
    return height ? mode->h : mode->w;
}
#define DEFAULT_FRONT_W (Psyz_Front1080 ? 1920 : DefaultFrontSize(false))
#define DEFAULT_FRONT_H (Psyz_Front1080 ? 1080 : DefaultFrontSize(true))
#else
// 16:9, like the Switch screen; 720 = 3 x 240 keeps integer scaling
#define DEFAULT_FRONT_W (Psyz_Front1080 ? 1920 : 1280)
#define DEFAULT_FRONT_H (Psyz_Front1080 ? 1080 : 720)
#endif

typedef struct {
    int w, h;
} WndSize;

static inline u8 color_5to8(unsigned int c5) {
    return (u8)((c5 * 255 + 15) / 31);
}
static inline unsigned int color_8to5(unsigned int c8) {
    return (c8 * 31 + 127) / 255;
}
static void ConvertRgb5551ToRgba8888(const u16* src, u8* dst, size_t pixels) {
    for (size_t i = 0; i < pixels; i++) {
        u16 v = src[i];
        dst[0] = color_5to8(v & 0x1F);
        dst[1] = color_5to8((v >> 5) & 0x1F);
        dst[2] = color_5to8((v >> 10) & 0x1F);
        dst[3] = (v & 0x8000) ? 0xFF : 0x00;
        dst += 4;
    }
}
static void ConvertRgba8888ToRgb5551(const u8* src, u16* dst, size_t pixels) {
    for (size_t i = 0; i < pixels; i++) {
        u16 v = (u16)color_8to5(src[0]);
        v |= (u16)(color_8to5(src[1]) << 5);
        v |= (u16)(color_8to5(src[2]) << 10);
        v |= (src[3] >= 0x80) ? 0x8000 : 0;
        dst[i] = v;
        src += 4;
    }
}

static inline bool RectsOverlap(
    int src_x, int src_y, int dst_x, int dst_y, int w, int h) {
    return src_x < dst_x + w && dst_x < src_x + w && src_y < dst_y + h &&
           dst_y < src_y + h;
}

static void* vram_convert_buf = NULL;
static size_t vram_convert_cap = 0;
static void* GetVramConvertBuffer(size_t size) {
    if (vram_convert_cap < size) {
        void* p = realloc(vram_convert_buf, size);
        if (!p) {
            ERRORF("failed to allocate %zu bytes", size);
            return NULL;
        }
        vram_convert_buf = p;
        vram_convert_cap = size;
    }
    return vram_convert_buf;
}

static bool disp_on = false;
static int set_disp_horiz = 256;
static PsyzAspectMode aspect_mode = PSYZ_ASPECT_DISPLAY;
static WndSize wnd_size_in_pixels = {0, 0};
static PsyzSize fb_size = {256, 240}; // PS1 display mode
static PsyzSize res_request = {0, 0}; // PSYZ_DEFAULT_RESOLUTION
static PsyzAnchor video_anchor = PSYZ_ANCHOR_CENTER;
static int video_scale; // Psyz_VideoSetScale, zero for the largest fit
static PsyzSize simulated_display;

static void SetWindowSizeInPixels(int width, int height) {
    if (!sdl3_window) {
        return;
    }
    wnd_size_in_pixels.w = width;
    wnd_size_in_pixels.h = height;
    float density = SDL_GetWindowPixelDensity(sdl3_window);
    if (density <= 0.0f) {
        density = 1.0f;
    }
    int actual_width = (int)(width / density + 0.5f);
    int actual_height = (int)(height / density + 0.5f);
    SDL_SetWindowSize(sdl3_window, actual_width, actual_height);
}

static float GetCurrentGameAspectRatio(int disp_w, int disp_h) {
    if (aspect_mode == PSYZ_ASPECT_DISPLAY) {
        return (4.0f / 3.0f) * ((float)set_disp_horiz / 256.0f);
    }
    if (disp_h <= 0) {
        return 4.0f / 3.0f;
    }
    return (float)disp_w / (float)disp_h;
}

// Fit a game of the given aspect ratio into the window, centering it and
// leaving black bars on the axis that does not fill.
static SDL_Rect FitGameToWindow(float game_aspect, WndSize win) {
    SDL_Rect r;
    if (game_aspect <= 0.0 || win.w <= 0 || win.h <= 0) {
        r.x = 0;
        r.y = 0;
        r.w = win.w;
        r.h = win.h;
        return r;
    }
    float window_aspect = (float)win.w / (float)win.h;
    if (window_aspect > game_aspect) {
        r.h = win.h;
        r.w = (int)(win.h * game_aspect + 0.5f);
    } else {
        r.w = win.w;
        r.h = (int)(win.w / game_aspect + 0.5f);
    }
    r.x = (win.w - r.w) / 2;
    r.y = (win.h - r.h) / 2;
    return r;
}

int Psyz_VideoSetAspectMode(PsyzAspectMode mode) {
    if (mode != PSYZ_ASPECT_DISPLAY && mode != PSYZ_ASPECT_SQUARE) {
        return -1;
    }
    aspect_mode = mode;
    return 0;
}

PsyzAspectMode Psyz_VideoGetAspectMode(void) { return aspect_mode; }

void Psyz_VideoSetLinearPresent(int on) { present_linear = on != 0; }

void Psyz_VideoSkipPresent(int on) { skip_present = on != 0; }

static Uint32 last_vsync_us = 0; // time of the last blocking Psyz_VideoVSync

// frame pacing state
static double target_frame_rate = VSYNC_NTSC;
static double target_frame_time_us = 1000000.0 / VSYNC_NTSC;
static Uint64 perf_frequency = 0;
static Uint64 last_frame_time = 0;
static Uint64 finish_time = 0;
static Uint64 pt_pad_read; // Psyz_PresentTimes: the first read since a swap
static Uint64 pt_limit;    // and the limiter's sleeps, in counter ticks
static Uint64 pt_events;   // and the event pump of VSync()

static void LimiterSleep(Uint64 ticks) {
    const Uint64 t0 = SDL_GetPerformanceCounter();
    SDL_DelayPrecise(SDL_NS_PER_SECOND * ticks / perf_frequency);
    pt_limit += SDL_GetPerformanceCounter() - t0;
}
static Uint64 frame_deadline = 0; // when the frame limiter releases the frame
static PsyzVsyncMode vsync_mode = PSYZ_VSYNC_AUTO;
static PsyzDitherMode dither_mode = PSYZ_DITHER_AUTO;
static bool use_driver_vsync = false;
static double driver_frame_time_us = 1000000.0 / VSYNC_NTSC; // screen period
static int gpu_stats_sleeps; // timer waits since the last PSYZ_FPS_LOG line
static PsyzVideoStats gpu_stats = {0};

static void PollEvents(void);

// overlay callbacks shared across backends
static PsyzOverlayEventCB_SDL3 overlay_event_cb;
PsyzOverlayEventCB_SDL3 Psyz_OverlayEvent_SDL3(PsyzOverlayEventCB_SDL3 cb) {
    const PsyzOverlayEventCB_SDL3 prev = overlay_event_cb;
    overlay_event_cb = cb;
    return prev;
}

static PsyzOverlayFrameCB overlay_frame_cb;
PsyzOverlayFrameCB Psyz_OverlayFrameCB(PsyzOverlayFrameCB cb) {
    const PsyzOverlayFrameCB prev = overlay_frame_cb;
    overlay_frame_cb = cb;
    return prev;
}

static PsyzUnderlayCB underlay_cb;
void Psyz_UnderlayCB(PsyzUnderlayCB cb) { underlay_cb = cb; }
static PsyzUnderlayCoversCB underlay_covers_cb;
void Psyz_UnderlayCoversCB(PsyzUnderlayCoversCB cb) { underlay_covers_cb = cb; }

static PsyzOverlayDestroyCB overlay_destroy_cb;
PsyzOverlayDestroyCB Psyz_OverlayDestroyCB(PsyzOverlayDestroyCB cb) {
    const PsyzOverlayDestroyCB prev = overlay_destroy_cb;
    overlay_destroy_cb = cb;
    return prev;
}

void Psyz_SetTitle(const char* str) {
    strncpy(window_title, str, sizeof(window_title) - 1);
    window_title[sizeof(window_title) - 1] = 0;
    if (sdl3_window) {
        SDL_SetWindowTitle(sdl3_window, window_title);
    }
}

static PsyzSize Sdl3Common_DisplaySize(void) {
    PsyzSize s = simulated_display;
    if (s.w > 0 && s.h > 0) {
        return s;
    }
    s.w = 0;
    s.h = 0;
    if (sdl3_window) {
        SDL_GetWindowSizeInPixels(sdl3_window, &s.w, &s.h);
    }
    return s;
}

// call at the end of InitPlatform, after is_platform_init_successful is set.
// at the moment is just used to parse the PSYZ_VIDEO_DISPLAY env var.
static void Sdl3Common_VideoInit(void) {
    const char* env = SDL_getenv("PSYZ_VIDEO_DISPLAY");
    int w = 0, h = 0;
    if (env && SDL_sscanf(env, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
        simulated_display.w = w;
        simulated_display.h = h;
    }
}

PsyzSize Psyz_VideoGetDisplaySize(void) {
    if (!sdl3_window) {
        InitPlatform();
    }
    return Sdl3Common_DisplaySize();
}

int Psyz_VideoSimulateDisplay(PsyzSize size) {
    if (size.w < 0 || size.h < 0 || (size.w == 0) != (size.h == 0)) {
        return -1;
    }
    simulated_display = size;
    return 0;
}

int Psyz_VideoSetResolution(PsyzSize size) {
    const PsyzSize max = {VIDEO_LAYOUT_MAX_REQUEST, VIDEO_LAYOUT_MAX_REQUEST};
    if (!VideoLayout_IsRequestValid(size, max)) {
        return -1;
    }
    res_request = size;
    return 0;
}

int Psyz_VideoSetAnchor(PsyzAnchor anchor) {
    if (!VideoLayout_IsValidAnchor(anchor)) {
        return -1;
    }
    video_anchor = anchor;
    return 0;
}

PsyzAnchor Psyz_VideoGetAnchor(void) { return video_anchor; }

int Psyz_VideoSetScale(int scale) {
    if (scale < 0) {
        return -1;
    }
    video_scale = scale;
    return 0;
}

static int keep_rows[2]; // Psyz_VideoSetKeepRows

int Psyz_VideoSetKeepRows(int y0, int y1) {
    if (y1 < y0) {
        return -1;
    }
    keep_rows[0] = y0;
    keep_rows[1] = y1;
    return 0;
}

static VideoLayout ResolveVideoLayout(void) {
    VideoLayoutIn in = {0};
    VideoLayout layout;
    in.display = Sdl3Common_DisplaySize();
    in.fb = fb_size;
    in.request = res_request;
    in.anchor = video_anchor;
    in.aspect = aspect_mode;
    in.range_w = set_disp_horiz;
    in.max_canvas.w = VRAM_W;
    in.max_canvas.h = VRAM_H;
    in.scale = video_scale;
    in.keep_y0 = keep_rows[0];
    in.keep_y1 = keep_rows[1];
    if (video_scale > 0) {
        // the canvas is a host texture, not VRAM: 960x540 must fit
        in.max_canvas.w = in.max_canvas.h = 2048;
    }
    VideoLayout_Resolve(&in, &layout);
    return layout;
}

PsyzRect Psyz_VideoGetDrawArea(void) {
    Psyz_VideoGetDisplaySize();
    return ResolveVideoLayout().screen;
}

PsyzRect Psyz_VideoGetPresentArea(void) {
    Psyz_VideoGetDisplaySize();
    return ResolveVideoLayout().present;
}

// In native mode each framebuffer gets a canvas: primitives drawn inside a
// framebuffer land on its canvas and get copied back to VRAM before reads.
// This avoids the need of expanding the emulated PS1 VRAM.
#define FB_COUNT 2
#define CANVAS_DISCARDED INT_MIN
typedef struct {
    int x, y;
} FbOrigin;
static FbOrigin fb_origins[FB_COUNT];
static int fb_origin_count;
static int fb_last_index;
static SDL_Rect canvas_dirty[FB_COUNT]; // VRAM rect not copied back yet
static FbOrigin canvas_shift[FB_COUNT]; // VRAM to canvas shift of the content
static bool internal_res_auto;

static int FindFbByOrigin(int x, int y) {
    for (int i = 0; i < fb_origin_count; i++) {
        if (fb_origins[i].x == x && fb_origins[i].y == y) {
            return i;
        }
    }
    return -1;
}

static SDL_Rect GetFbRect(int fb_index) {
    return (SDL_Rect){fb_origins[fb_index].x, fb_origins[fb_index].y, fb_size.w,
                      fb_size.h};
}

static void DiscardCanvas(int fb_index) {
    canvas_dirty[fb_index] = (SDL_Rect){0, 0, 0, 0};
    canvas_shift[fb_index].x = CANVAS_DISCARDED;
}

static int AddFbOrigin(int x, int y, bool* replaced) {
    int fb_index = FindFbByOrigin(x, y);
    *replaced = fb_index < 0;
    if (fb_index < 0) {
        fb_index =
            fb_origin_count < FB_COUNT ? fb_origin_count++ : fb_last_index ^ 1;
        fb_origins[fb_index].x = x;
        fb_origins[fb_index].y = y;
    }
    fb_last_index = fb_index;
    return fb_index;
}

static int FindFbContaining(int x, int y) {
    bool replaced;
    if (fb_origin_count == 0) {
        int fb_index = AddFbOrigin(x, y, &replaced);
        DiscardCanvas(fb_index);
        return fb_index;
    }
    for (int i = 0; i < fb_origin_count; i++) {
        if (x >= fb_origins[i].x && x < fb_origins[i].x + fb_size.w &&
            y >= fb_origins[i].y && y < fb_origins[i].y + fb_size.h) {
            return i;
        }
    }
    return -1;
}

static FbOrigin GetCanvasShift(const VideoLayout* l, int fb_index) {
    return (FbOrigin){-fb_origins[fb_index].x - l->screen.sx,
                      -fb_origins[fb_index].y - l->screen.sy};
}

static bool IsCanvasLayoutCurrent(const VideoLayout* l, int fb_index) {
    FbOrigin shift = GetCanvasShift(l, fb_index);
    return canvas_shift[fb_index].x == shift.x &&
           canvas_shift[fb_index].y == shift.y;
}

// maps a VRAM rect to canvas pixels, edges touching the framebuffer extend
static SDL_Rect MapVramToCanvas(
    const VideoLayout* l, int fb_index, SDL_Rect vram, int extend) {
    PsyzRect r = VideoLayout_MapArea(
        l, fb_origins[fb_index].x, fb_origins[fb_index].y,
        Psyz_RectFromSize(vram.x, vram.y, vram.w, vram.h), extend);
    return (SDL_Rect){r.sx, r.sy, r.ex - r.sx, r.ey - r.sy};
}

static void InvalidateCanvas(
    const VideoLayout* l, int fb_index, SDL_Rect vram) {
    FbOrigin shift = GetCanvasShift(l, fb_index);
    SDL_Rect fb = GetFbRect(fb_index);
    SDL_Rect canvas = {-shift.x, -shift.y, l->canvas.w, l->canvas.h};
    if (!SDL_GetRectIntersection(&vram, &fb, &vram) ||
        !SDL_GetRectIntersection(&vram, &canvas, &vram)) {
        return;
    }
    SDL_GetRectUnion(&canvas_dirty[fb_index], &vram, &canvas_dirty[fb_index]);
    canvas_shift[fb_index] = shift;
}

static SDL_Rect GetCanvasPresentRect(
    const VideoLayout* l, int win_w, int win_h) {
    PsyzSize sim = simulated_display;
    PsyzRect p = l->present;
    if (sim.w > 0 && sim.h > 0) {
        PsyzRect fit = VideoLayout_Present((PsyzSize){win_w, win_h}, sim, sim);
        int fw = (int)Psyz_GetRectWidth(fit), fh = (int)Psyz_GetRectHeight(fit);
        p = (PsyzRect){fit.sx + p.sx * fw / sim.w, fit.sy + p.sy * fh / sim.h,
                       fit.sx + p.ex * fw / sim.w, fit.sy + p.ey * fh / sim.h};
    }
    return (SDL_Rect){p.sx, p.sy, p.ex - p.sx, p.ey - p.sy};
}

static unsigned GetAutoInternalRes(const VideoLayout* l) {
    int n;
    if (!l->native) {
        return 1;
    }
    n = MIN((int)Psyz_GetRectWidth(l->present) / l->canvas.w,
            (int)Psyz_GetRectHeight(l->present) / l->canvas.h);
    return (unsigned)CLAMP(n, 1, PSYZ_INTERNAL_RES_MAX);
}

static bool OverlapsDirtyCanvas(SDL_Rect r, SDL_Rect pending) {
    if (SDL_HasRectIntersection(&r, &pending)) {
        return true;
    }
    for (int i = 0; i < fb_origin_count; i++) {
        if (SDL_HasRectIntersection(&r, &canvas_dirty[i])) {
            return true;
        }
    }
    return false;
}

static inline u_char To15BitChannel(u_char c) {
    return (u_char)(((c >> 3) * 255 + 15) / 31);
}

static bool PrimSamplesDirtyFb(
    const u_long* p, int len, bool is_poly, bool is_gouraud, u16 cur_tpage,
    SDL_Rect pending) {
    const int tpage_word = is_gouraud ? 5 : 4;
    if (len <= (is_poly ? tpage_word : 2)) {
        return false;
    }
    u16 clut = (u16)(p[2] >> 16);
    u16 tpage = is_poly ? (u16)(p[tpage_word] >> 16) : cur_tpage;
    int bpp = MIN((tpage >> 7) & 3, 2);
    SDL_Rect page = {(tpage & 15) * 64, ((tpage >> 4) & 1) * 256, 64 << bpp,
                     256};
    SDL_Rect pal = {(clut & 63) * 16, (clut >> 6) & 511, bpp ? 256 : 16, 1};
    return OverlapsDirtyCanvas(page, pending) ||
           (bpp < 2 && OverlapsDirtyCanvas(pal, pending));
}

static double GetElapsedMicroseconds(Uint64 start, Uint64 end) {
    return ((double)(end - start) * 1000000.0) / (double)perf_frequency;
}

static void ConfigureVSync(double target_fps) {
    if (vsync_mode == PSYZ_VSYNC_ON) {
        use_driver_vsync = PlatformBackend_SetDriverVsync(true);
        driver_frame_time_us = 1000000.0 / target_fps;
        INFOF("vsync forced ON (driver VSync)");
        return;
    }
    if (vsync_mode == PSYZ_VSYNC_OFF) {
        PlatformBackend_SetDriverVsync(false);
        use_driver_vsync = false;
        INFOF("vsync forced OFF (frame limiter)");
        return;
    }
    if (vsync_mode == PSYZ_VSYNC_LIMITLESS) {
        PlatformBackend_SetDriverVsync(false);
        use_driver_vsync = false;
        INFOF("vsync forced OFF, internal frame limiter disabled");
        return;
    }

    SDL_DisplayID display_id = SDL_GetDisplayForWindow(sdl3_window);
    if (!display_id) {
        display_id = SDL_GetPrimaryDisplay();
    }
    const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display_id);
    double detected_framerate = 60.0;
    if (mode && mode->refresh_rate > 0.0f) {
        detected_framerate = mode->refresh_rate;
    }

    const double target_time = 1.0 / target_fps;
    const double tolerance_us = target_time * 0.05;
    bool can_use_driver_vsync =
        fabs((1.0 / detected_framerate) - target_time) < tolerance_us;

    if (can_use_driver_vsync && PlatformBackend_SetDriverVsync(true)) {
        use_driver_vsync = true;
        driver_frame_time_us = 1000000.0 / detected_framerate;
        INFOF("detected %.2f Hz monitor, use driver VSync", detected_framerate);
    } else {
        PlatformBackend_SetDriverVsync(false);
        use_driver_vsync = false;
        INFOF("detected %.2f Hz monitor but targeting %.2f, use frame limiter",
              detected_framerate, target_fps);
    }
}

static void UpdateTargetFramerate(double fps) {
    target_frame_rate = fps;
    target_frame_time_us = 1000000.0 / fps;
    last_frame_time = SDL_GetPerformanceCounter();
    frame_deadline = last_frame_time;
    ConfigureVSync(target_frame_rate);
}

static bool SDLCALL Sdl3Common_AppEventWatch(void* userdata, SDL_Event* event) {
    (void)userdata;
    switch (event->type) {
    case SDL_EVENT_TERMINATING:
        SDL_SetAtomicInt(&quit_requested, 1);
        Psyz_AudioPause();
#ifdef PLATFORM_IOS
        Psyz_IosResetTouchControls();
#endif
        break;
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        SDL_SetAtomicInt(
            &resume_audio_on_foreground, Psyz_AudioIsPaused() ? 0 : 1);
        SDL_SetAtomicInt(&app_in_background, 1);
        Psyz_AudioPause();
#ifdef PLATFORM_IOS
        Psyz_IosResetTouchControls();
#endif
        break;
    case SDL_EVENT_DID_ENTER_BACKGROUND:
        if (!SDL_GetAtomicInt(&app_in_background)) {
            SDL_SetAtomicInt(
                &resume_audio_on_foreground, Psyz_AudioIsPaused() ? 0 : 1);
        }
        SDL_SetAtomicInt(&app_in_background, 1);
        Psyz_AudioPause();
#ifdef PLATFORM_IOS
        Psyz_IosResetTouchControls();
#endif
        break;
    case SDL_EVENT_WILL_ENTER_FOREGROUND:
        break;
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        SDL_SetAtomicInt(&app_in_background, 0);
        SDL_SetAtomicInt(&timing_reset_requested, 1);
        if (SDL_SetAtomicInt(&resume_audio_on_foreground, 0)) {
            Psyz_AudioUnpause();
        }
        break;
    default:
        break;
    }
    return true;
}

static void Sdl3Common_InstallAppEventWatch(void) {
    if (!app_event_watch_installed) {
        if (SDL_AddEventWatch(Sdl3Common_AppEventWatch, NULL)) {
            app_event_watch_installed = true;
        } else {
            WARNF("failed to install SDL lifecycle event watch: %s",
                  SDL_GetError());
        }
    }
}

static void Sdl3Common_ApplyPendingTimingReset(void) {
    if (!SDL_GetAtomicInt(&timing_reset_requested)) {
        return;
    }
    SDL_SetAtomicInt(&timing_reset_requested, 0);
    last_frame_time = SDL_GetPerformanceCounter();
    frame_deadline = last_frame_time;
    finish_time = last_frame_time;
    last_vsync_us = (Uint32)(SDL_GetTicksNS() / 1000);
    if (sdl3_window && is_platform_init_successful) {
        ConfigureVSync(target_frame_rate);
    }
}

static bool Sdl3Common_IsInBackground(void) {
    return SDL_GetAtomicInt(&app_in_background) != 0;
}

int Psyz_QuitRequested(void) { return SDL_GetAtomicInt(&quit_requested) != 0; }

// Initialize the timing/vsync state. Call once at the end of InitPlatform.
static void Sdl3Common_TimingInit(void) {
#ifdef __linux__
    // Wake up from sleeps as close as possible to the frame limiter deadline.
    // Fixes jittering on Linux. I only tested this on the default scheduler.
    prctl(PR_SET_TIMERSLACK, 1);
#endif
    last_vsync_us = (Uint32)(SDL_GetTicksNS() / 1000);
    perf_frequency = SDL_GetPerformanceFrequency();
    last_frame_time = SDL_GetPerformanceCounter();
    finish_time = last_frame_time;
    SDL_SetAtomicInt(&quit_requested, 0);
    SDL_SetAtomicInt(&app_in_background, 0);
    SDL_SetAtomicInt(&timing_reset_requested, 0);
    SDL_SetAtomicInt(&resume_audio_on_foreground, 0);
    Sdl3Common_InstallAppEventWatch();
    UpdateTargetFramerate(VSYNC_NTSC);
}

static void Sdl3Common_Shutdown(void) {
    if (Psyz_KernelShutdown()) {
        fprintf(stderr, "[exit] psyz_irq thread joined\n");
    }
    if (app_event_watch_installed) {
        SDL_RemoveEventWatch(Sdl3Common_AppEventWatch, NULL);
        app_event_watch_installed = false;
    }
#ifdef PLATFORM_IOS
    Psyz_IosDetachWindow();
#endif
    SDL_SetAtomicInt(&app_in_background, 0);
    SDL_SetAtomicInt(&timing_reset_requested, 0);
    SDL_SetAtomicInt(&resume_audio_on_foreground, 0);
}

// Paces `frames` vertical blanks since the previous call. Driver VSync
// already waited for one in the present and repeats it for the rest. The
// timer paces the game in both modes: a swap alone runs it at the screen's
// rate, 120 Hz after a mode change or on a screen that reports 60 Hz.
static void WaitForNextFrame(int frames) {
    double target_us = target_frame_time_us * frames;

#ifdef PLATFORM_WEB
    // yield to browser
    const Uint64 web_t0 = SDL_GetPerformanceCounter();
    for (; frames > 0; frames--) {
        Psyz_WebWaitForNextFrame();
    }
    pt_limit += SDL_GetPerformanceCounter() - web_t0;
#else
    if (use_driver_vsync) {
        for (int i = 1; i < frames; i++) {
            PlatformBackend_Present();
        }
    }
#ifdef __SWITCH__
    if (use_driver_vsync) { // its 60 Hz screen: the swap paces as before
        double floor_us = target_us - target_frame_time_us / 2;
        Uint64 floor_time =
            last_frame_time + (Uint64)(floor_us * (double)perf_frequency / 1e6);
        Uint64 current_time = SDL_GetPerformanceCounter();
        if (current_time < floor_time) {
            LimiterSleep(floor_time - current_time);
        }
    } else
#endif
    if (vsync_mode != PSYZ_VSYNC_LIMITLESS) {
        // Under driver VSync the deadlines follow the screen's own period
        // (no beat against 59.94 Hz) and a frame may end a quarter period
        // early, so a swap that waited for its blank never waits for the next.
        Uint64 current_time = SDL_GetPerformanceCounter();
        double us = use_driver_vsync ? driver_frame_time_us * frames : target_us;
        Uint64 period = (Uint64)(us * (double)perf_frequency / 1e6);
        Uint64 slack = use_driver_vsync ? period / 4 : 0;
        frame_deadline += period;
        if (current_time > frame_deadline + period) {
            frame_deadline = current_time;
        } else if (current_time + slack < frame_deadline) {
            LimiterSleep(frame_deadline - slack - current_time);
            gpu_stats_sleeps++;
        }
    }
#endif

    Uint64 frame_end_time = SDL_GetPerformanceCounter();
    gpu_stats.last_frame_time_us =
        GetElapsedMicroseconds(last_frame_time, frame_end_time);
    gpu_stats.last_draw_time_us =
        GetElapsedMicroseconds(last_frame_time, finish_time);
    gpu_stats.target_frame_time_us = target_us;
    gpu_stats.total_frames++;
    gpu_stats.using_driver_vsync = use_driver_vsync;

#ifdef PSYZ_FRAME_STATS
    // Busy time is frame start to glFinish: game logic plus GPU work, without
    // the swap wait. A vsync-capped fps alone hides how much headroom is left.
    {
        static double busy_sum, busy_max, wall_sum;
        static int n;
        double busy = gpu_stats.last_draw_time_us;
        busy_sum += busy;
        wall_sum += gpu_stats.last_frame_time_us;
        if (busy > busy_max) {
            busy_max = busy;
        }
        if (++n == 60) {
            fprintf(stderr, "[frame] fps=%.1f busy_avg=%.2fms busy_max=%.2fms\n",
                    60e6 / wall_sum, busy_sum / 60e3, busy_max / 1e3);
            fflush(stderr);
#ifdef __SWITCH__
            extern int g_LogSync; // sotn.ini log_sync
            if (g_LogSync) {
                fsync(fileno(stderr)); // keep the number if the game crashes
            }
#endif
            busy_sum = busy_max = wall_sum = 0;
            n = 0;
        }
    }
#endif

    // PSYZ_FPS_LOG=1: the game's frame rate about every 10 s
    {
        static int on = -1, calls, blanks;
        static Uint64 t0;
        if (on < 0) {
            on = SDL_getenv("PSYZ_FPS_LOG") != NULL;
            t0 = frame_end_time;
        }
        calls++;
        if (on && (blanks += frames) >= 600) {
            double sec = GetElapsedMicroseconds(t0, frame_end_time) / 1e6;
            INFOF("%d frames, %d vblanks in %.2f s: %.2f vblanks/s (%s, %d "
                  "timer waits)",
                  calls, blanks, sec, blanks / sec,
                  use_driver_vsync ? "driver VSync" : "frame limiter",
                  gpu_stats_sleeps);
            calls = blanks = gpu_stats_sleeps = 0;
            t0 = frame_end_time;
        }
    }

    last_frame_time = frame_end_time;
}

int Psyz_VideoVSync(int mode) {
    Uint32 now_us;
    unsigned short ret;
    Sdl3Common_ApplyPendingTimingReset();
    if (mode < 0) {
        return (int)((double)SDL_GetTicksNS() * target_frame_rate / 1e9);
    }
    // a line is approximated as 64 us
    now_us = (Uint32)(SDL_GetTicksNS() / 1000);
    ret = (unsigned short)((now_us - last_vsync_us) >> 6);
    if (mode == 0 || mode > 1) {
        if (!skip_present) {
            PlatformBackend_Present();
        } else {
            PlatformBackend_SkipPresent();
        }
        const Uint64 events_t0 = SDL_GetPerformanceCounter();
        PollEvents();
        pt_events += SDL_GetPerformanceCounter() - events_t0;
        WaitForNextFrame(mode > 1 ? mode : 1);
        last_vsync_us = (Uint32)(SDL_GetTicksNS() / 1000);
    }
    return ret;
}

int Psyz_VideoSetVsyncMode(PsyzVsyncMode mode) {
    if (mode < 0 || mode > 3) {
        return -1;
    }
    vsync_mode = mode;
    if (sdl3_window && is_platform_init_successful) {
        ConfigureVSync(target_frame_rate);
    }
    return 0;
}

PsyzVsyncMode Psyz_VideoGetVsyncMode(void) { return vsync_mode; }

static int s_dither = 0;
static inline int GetCurrentDither(void) {
    if (dither_mode == PSYZ_DITHER_OFF) {
        return 0;
    }
    return s_dither;
}

static inline void SetDither(int dither) { s_dither = dither; }

static inline int CanPolyDither(int isGouraud, int isTextured, int isShadeTex) {
    return GetCurrentDither() && (isGouraud || (isTextured && isShadeTex));
}

static int CanLineDither(void) { return GetCurrentDither(); }

int Psyz_VideoSetDitheringMode(PsyzDitherMode mode) {
    if (mode != PSYZ_DITHER_AUTO && mode != PSYZ_DITHER_OFF) {
        return -1;
    }
    if (dither_mode == mode) {
        return 0;
    }
    if (GetCurrentDither() != (mode == PSYZ_DITHER_OFF ? 0 : s_dither)) {
        Draw_FlushBuffer();
    }
    dither_mode = mode;
    return 0;
}

PsyzDitherMode Psyz_VideoGetDitheringMode(void) { return dither_mode; }

int Psyz_VideoStats(PsyzVideoStats* stats) {
    if (!stats || !is_platform_init_successful) {
        return -1;
    }
    *stats = gpu_stats;
    return 0;
}

struct Gamepad {
    SDL_JoystickID id;
    SDL_Gamepad* dev;
    const char* name;
};
static bool is_pads_init = false;
static struct Gamepad gamepads[16] = {0};
// the gamepad that gave the last input or connected last (Psyz_PadsFamily);
// SDL_GAMEPAD_TYPE_COUNT: none yet
static SDL_GamepadType active_type = SDL_GAMEPAD_TYPE_COUNT;

static void UpdatePlatformTouchControls(void) {
#ifdef PLATFORM_IOS
    Psyz_IosSetTouchControlsVisible(is_pads_init && !gamepads[0].dev);
#endif
}

static void AddGamepad(SDL_JoystickID id) {
    int i;
    for (i = 0; i < LEN(gamepads); i++) {
        if (gamepads[i].id == id) {
            return;
        }
    }
    for (i = 0; i < LEN(gamepads); i++) {
        if (!gamepads[i].id) {
            break;
        }
    }
    if (i == LEN(gamepads)) {
        ERRORF("too many gamepads connected");
        return;
    }

    SDL_Gamepad* dev = SDL_OpenGamepad(id);
    if (!dev) {
        ERRORF("failed to open gamepad %d", (int)id);
        return;
    }
    gamepads[i].id = id;
    gamepads[i].dev = dev;
    gamepads[i].name = SDL_GetGamepadName(dev);
    active_type = SDL_GetGamepadType(dev);
    INFOF("connected %s (type %s, rumble %s)", gamepads[i].name,
          SDL_GetGamepadStringForType(SDL_GetGamepadType(dev)),
          SDL_GetBooleanProperty(SDL_GetGamepadProperties(dev),
                                 SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)
              ? "yes"
              : "no");
    UpdatePlatformTouchControls();
}

static void RemoveGamepad(SDL_JoystickID id) {
    int i;
    for (i = 0; i < LEN(gamepads); i++) {
        if (gamepads[i].id == id) {
            break;
        }
    }
    if (i == LEN(gamepads)) {
        WARNF("gamepad already removed");
        return;
    }

    SDL_CloseGamepad(gamepads[i].dev);
    for (; i + 1 < LEN(gamepads); i++) {
        gamepads[i] = gamepads[i + 1];
    }
    gamepads[LEN(gamepads) - 1] = (struct Gamepad){0};
    if (gamepads[0].dev) {
        active_type = SDL_GetGamepadType(gamepads[0].dev);
    }
    UpdatePlatformTouchControls();
}

extern int g_BackgroundInput;
void MyPadInit(int mode) {
    (void)mode;
    if (!SDL_WasInit(SDL_INIT_GAMEPAD)) {
        // extra mappings (SDL's gamecontrollerdb format) next to the program;
        // SDL ignores a missing file
        if (g_BackgroundInput) { // joystick events reach an unfocused window
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        }
        if (!SDL_GetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE)) {
            SDL_SetHint(SDL_HINT_GAMECONTROLLERCONFIG_FILE,
                        "gamecontrollerdb.txt");
        }
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            ERRORF("failed to initialize SDL_INIT_GAMEPAD");
            return;
        }
    }

    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids) {
        for (int i = 0; i < count; i++) {
            AddGamepad(ids[i]);
        }
        SDL_free(ids);
    }
    is_pads_init = true;
    UpdatePlatformTouchControls();
}

// Gamepad codes: the SDL buttons, then the two triggers.
#define TRIGGER_L SDL_GAMEPAD_BUTTON_COUNT
#define TRIGGER_R (SDL_GAMEPAD_BUTTON_COUNT + 1)
#define GAMEPAD_CODES (SDL_GAMEPAD_BUTTON_COUNT + 2)

// The host input of each PS button (bit b of the pad word): an SDL scancode
// of player 1's keyboard, a gamepad button by position. Psyz_PadsMap.
static const int pad_map_default[2][PSYZ_PAD_BUTTONS] = {
    {SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_Q, SDL_SCANCODE_R,
     SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_X, SDL_SCANCODE_Z,
     SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_1, SDL_SCANCODE_2,
     SDL_SCANCODE_RETURN, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT,
     SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT},
    {TRIGGER_L, TRIGGER_R, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,
     SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_NORTH,
     SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH,
     SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_BACK,
     SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
     SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_DPAD_UP,
     SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_DOWN,
     SDL_GAMEPAD_BUTTON_DPAD_LEFT},
};
static int pad_map[2][PSYZ_PAD_BUTTONS];
static bool pad_map_ready;

void Psyz_PadsMapReset(void) {
    memcpy(pad_map, pad_map_default, sizeof(pad_map));
    pad_map_ready = true;
}

int Psyz_PadsMap(PsyzInputDevice dev, int bit, int code) {
    int old, codes = dev == PSYZ_INPUT_KEY ? SDL_SCANCODE_COUNT : GAMEPAD_CODES;
    if ((dev != PSYZ_INPUT_KEY && dev != PSYZ_INPUT_GAMEPAD) || bit < 0 ||
        bit >= PSYZ_PAD_BUTTONS) {
        return PSYZ_INPUT_UNKNOWN;
    }
    if (!pad_map_ready) {
        Psyz_PadsMapReset();
    }
    old = pad_map[dev][bit];
    if (code >= PSYZ_INPUT_NONE && code < codes) {
        pad_map[dev][bit] = code;
    }
    return old;
}

static bool GamepadHeld(SDL_Gamepad* d, int code) {
    if (code == TRIGGER_L || code == TRIGGER_R) {
        return SDL_GetGamepadAxis(d, code == TRIGGER_L
                                         ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER
                                         : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >
               8000;
    }
    return code >= 0 && SDL_GetGamepadButton(d, (SDL_GamepadButton)code);
}

int Psyz_PadsHeld(PsyzInputDevice dev) {
    int i, j, n = 0;
    if (dev == PSYZ_INPUT_KEY) {
        const bool* k = SDL_GetKeyboardState(&n);
        for (i = 1; k && i < n; i++) {
            if (k[i]) {
                return i;
            }
        }
        return PSYZ_INPUT_NONE;
    }
    for (j = 0; j < LEN(gamepads) && gamepads[j].dev; j++) {
        for (i = 0; i < GAMEPAD_CODES; i++) {
            if (GamepadHeld(gamepads[j].dev, i)) {
                return i;
            }
        }
    }
    return PSYZ_INPUT_NONE;
}

const char* Psyz_PadsInputName(PsyzInputDevice dev, int code) {
    static char num[16];
    const char* s = NULL;
    if (code < 0) {
        return "none";
    }
    if (dev == PSYZ_INPUT_KEY) {
        s = SDL_GetScancodeName((SDL_Scancode)code);
    } else if (code == TRIGGER_L || code == TRIGGER_R) {
        s = SDL_GetGamepadStringForAxis(code == TRIGGER_L
                                            ? SDL_GAMEPAD_AXIS_LEFT_TRIGGER
                                            : SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
    } else {
        s = SDL_GetGamepadStringForButton((SDL_GamepadButton)code);
    }
    if (s && *s) {
        return s;
    }
    SDL_snprintf(num, sizeof(num), "#%d", code);
    return num;
}

int Psyz_PadsInputFromName(PsyzInputDevice dev, const char* name) {
    SDL_GamepadButton b;
    SDL_GamepadAxis a;
    SDL_Scancode k;
    if (!SDL_strcasecmp(name, "none")) {
        return PSYZ_INPUT_NONE;
    }
    if (name[0] == '#' && name[1]) {
        int code = SDL_atoi(name + 1);
        return code >= 0 && code < (dev == PSYZ_INPUT_KEY ? SDL_SCANCODE_COUNT
                                                          : GAMEPAD_CODES)
                   ? code
                   : PSYZ_INPUT_UNKNOWN;
    }
    if (dev == PSYZ_INPUT_KEY) {
        k = SDL_GetScancodeFromName(name);
        return k != SDL_SCANCODE_UNKNOWN ? (int)k : PSYZ_INPUT_UNKNOWN;
    }
    b = SDL_GetGamepadButtonFromString(name);
    if (b != SDL_GAMEPAD_BUTTON_INVALID) {
        return (int)b;
    }
    a = SDL_GetGamepadAxisFromString(name);
    return a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER    ? TRIGGER_L
           : a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ? TRIGGER_R
                                                 : PSYZ_INPUT_UNKNOWN;
}

PsyzPadFamily Psyz_PadsFamily(void) {
    switch (active_type) {
    case SDL_GAMEPAD_TYPE_COUNT:
        return PSYZ_PAD_FAMILY_NONE;
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return PSYZ_PAD_FAMILY_PLAYSTATION;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return PSYZ_PAD_FAMILY_NINTENDO;
    default:
        return PSYZ_PAD_FAMILY_XBOX;
    }
}

static unsigned int PadRead_Keyboard(void) {
    int n = 0;
    const bool* keyb = SDL_GetKeyboardState(&n);
    unsigned int r = 0;
    if (!pad_map_ready) {
        Psyz_PadsMapReset();
    }
    for (int i = 0; keyb && i < PSYZ_PAD_BUTTONS; i++) {
        int c = pad_map[PSYZ_INPUT_KEY][i];
        if (c >= 0 && c < n && keyb[c]) {
            r |= 1U << i;
        }
    }
    return r;
}

static unsigned int PadRead_Gamepad(struct Gamepad* g) {
    unsigned int r = 0;
    if (!g || !g->dev) {
        return 0;
    }
    if (!pad_map_ready) {
        Psyz_PadsMapReset();
    }
    for (int i = 0; i < PSYZ_PAD_BUTTONS; i++) {
        if (GamepadHeld(g->dev, pad_map[PSYZ_INPUT_GAMEPAD][i])) {
            r |= 1U << i;
        }
    }
    if (r) {
        active_type = SDL_GetGamepadType(g->dev);
    }
    return r;
}

// controller_background (sotn.ini): 1 (the default) = the controller works while the
// window has no input focus; 0 = a window without focus reads no controller.
// The keyboard and the mouse come from the OS to the focused window only.
// SOTN_INPUT_ALWAYS=1 keeps the controller (hidden test runs).
int g_BackgroundInput = 1;
static bool InputBlocked(void) {
#ifdef __SWITCH__
    return false;
#else
    static int always = -1;
    if (always < 0) {
        const char* e = getenv("SOTN_INPUT_ALWAYS");
        always = e && *e == '1';
    }
    return !always && !g_BackgroundInput && sdl3_window &&
           !(SDL_GetWindowFlags(sdl3_window) & SDL_WINDOW_INPUT_FOCUS);
#endif
}

int Psyz_ControllerBlocked(void) { return InputBlocked(); }

static unsigned int SinglePadRead(int id) {
    if (!is_pads_init) {
        WARNF("PadInit not called");
        return 0;
    }
    if (id < 0 || id >= LEN(gamepads)) {
        WARNF("invalid pad id %d", id);
        return 0;
    }
    if (!pt_pad_read) {
        pt_pad_read = SDL_GetPerformanceCounter();
    }

    u_long pressed = 0;
    if (id == 0) {
        if (SDL_HasKeyboard()) {
            pressed |= PadRead_Keyboard();
        }
#ifdef PLATFORM_IOS
        pressed |= Psyz_IosReadTouchControls();
#endif
    }
    return pressed | (InputBlocked() ? 0 : PadRead_Gamepad(&gamepads[id]));
}

static unsigned char AxisToByte(short v) {
    int u = ((int)v + 32768) >> 8;
    if (u < 0) {
        u = 0;
    }
    if (u > 0xFF) {
        u = 0xFF;
    }
    return (unsigned char)u;
}

static bool PortHasHostInput(int port) {
    if (port < 0 || port >= LEN(gamepads)) {
        return false;
    }
    if (gamepads[port].dev) {
        return true;
    }
    if (port == 0 && SDL_HasKeyboard()) {
        return true;
    }
#ifdef PLATFORM_IOS
    if (port == 0 && Psyz_IosTouchControlsActive()) {
        return true;
    }
#endif
    return false;
}

static void BuildPadFrame(int port, PsyzControllerKind kind, char* buf) {
    memset(buf, 0, PSYZ_PAD_BUF_LEN);
    // No physical input for this port -> report as disconnected regardless of
    // the requested kind. Games look at buf[0]=0xFF / buf[1]=0xFF to know.
    if (kind != PSYZ_CTRL_DISCONNECTED && !PortHasHostInput(port)) {
        kind = PSYZ_CTRL_DISCONNECTED;
    }
    buf[0] = 0x00;
    buf[1] = (char)kind;

    switch (kind) {
    case PSYZ_CTRL_DIGITAL_PAD:
    case PSYZ_CTRL_ANALOG_PAD:
    case PSYZ_CTRL_ANALOG_STICK: {
        unsigned int pressed = SinglePadRead(port);
        if (kind == PSYZ_CTRL_ANALOG_STICK) {
            // The analog stick (SCPH-1110) has no L3/R3; on real hardware
            // those bits always read as released.
            pressed &= ~(PADi | PADj);
        }
        buf[2] = (char)(~(pressed >> 8) & 0xFF);
        buf[3] = (char)(~pressed & 0xFF);

        if (kind == PSYZ_CTRL_DIGITAL_PAD) {
            break;
        }
        unsigned char rx = 0x80, ry = 0x80, lx = 0x80, ly = 0x80;
        if (gamepads[port].dev && !InputBlocked()) {
            SDL_Gamepad* d = gamepads[port].dev;
            rx = AxisToByte(SDL_GetGamepadAxis(d, SDL_GAMEPAD_AXIS_RIGHTX));
            ry = AxisToByte(SDL_GetGamepadAxis(d, SDL_GAMEPAD_AXIS_RIGHTY));
            lx = AxisToByte(SDL_GetGamepadAxis(d, SDL_GAMEPAD_AXIS_LEFTX));
            ly = AxisToByte(SDL_GetGamepadAxis(d, SDL_GAMEPAD_AXIS_LEFTY));
        }
        buf[4] = (char)rx;
        buf[5] = (char)ry;
        buf[6] = (char)lx;
        buf[7] = (char)ly;
        break;
    }
    case PSYZ_CTRL_MOUSE:
        // TODO: read SDL mouse state into buf[3] buttons and buf[4..5] motion
        buf[2] = (char)0xFF;
        buf[3] = (char)0xFC;
        buf[4] = 0x00;
        buf[5] = 0x00;
        break;
    case PSYZ_CTRL_KEYBOARD:
        LOG_ONCE("keyboard controller kind not implemented");
        break;
    case PSYZ_CTRL_DISCONNECTED:
        memset(buf, 0xFF, PSYZ_PAD_BUF_LEN);
        break;
    default:
        WARNF("unknown controller kind 0x%02X", (unsigned)kind);
        break;
    }
}

void Psyz_PadsPoll(void) {
    char frame[PSYZ_PAD_BUF_LEN];

    PollEvents();
    for (int port = 0; port < 2; port++) {
        BuildPadFrame(
            port, Psyz_PadsSetKind(port, 0, PSYZ_CTRL_QUERY_KIND), frame);
        Psyz_PadsSet(port, frame, sizeof(frame));
    }
}

#ifndef PLATFORM_IOS
// Borderless desktop fullscreen: no mode change, so alt-tab and the
// desktop's refresh rate stay as they are. A hidden window takes the flag
// when it is shown, so no sync then.
static void SetFullScreen(bool isFullscreen) {
    // fullscreen takes the display's size: not with a forced 1920x1080
    if (!sdl3_window || Psyz_Front1080) {
        return;
    }
    if (is_fullscreen == isFullscreen) {
        return;
    }
    is_fullscreen = isFullscreen;
    if (is_fullscreen) {
        SDL_SetWindowFullscreenMode(sdl3_window, NULL);
        if (!SDL_SetWindowFullscreen(sdl3_window, true)) {
            WARNF("failed to enter fullscreen: %s", SDL_GetError());
            is_fullscreen = false;
            return;
        }
        INFOF("entered borderless desktop fullscreen");
    } else {
        SDL_SetWindowFullscreen(sdl3_window, false);
        INFOF("returned to windowed mode");
    }
    if (!is_window_visible) {
        return;
    }
    SDL_SyncWindow(sdl3_window);
    SDL_GetWindowSizeInPixels(
        sdl3_window, &wnd_size_in_pixels.w, &wnd_size_in_pixels.h);
}

// the Psyz_VideoSetFullscreen value from before the window was shown
static void ApplyPendingFullscreen(void) {
    if (pending_fullscreen >= 0) {
        SetFullScreen(pending_fullscreen != 0);
        pending_fullscreen = -1;
    }
}
#endif

void Psyz_VideoSetFullscreen(int on) {
#ifndef PLATFORM_IOS
    if (!sdl3_window || !is_window_visible) {
        pending_fullscreen = on != 0;
        return;
    }
    SetFullScreen(on != 0);
#else
    (void)on;
#endif
}

int Psyz_VideoGetFullscreen(void) {
#ifndef PLATFORM_IOS
    return pending_fullscreen >= 0 ? pending_fullscreen : is_fullscreen;
#else
    return 0;
#endif
}

static void PollEvents(void) {
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (overlay_event_cb) {
            overlay_event_cb(&event);
        }
        switch (event.type) {
        case SDL_EVENT_GAMEPAD_ADDED:
            AddGamepad(event.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            RemoveGamepad(event.gdevice.which);
            break;
        case SDL_EVENT_QUIT:
            SDL_SetAtomicInt(&quit_requested, 1);
            break;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            SDL_GetWindowSizeInPixels(
                sdl3_window, &wnd_size_in_pixels.w, &wnd_size_in_pixels.h);
#ifdef __SWITCH__
            // SDL's Switch driver sets 720p or 1080p on a dock change
            if (Psyz_Front1080 && (wnd_size_in_pixels.w != 1920 ||
                                   wnd_size_in_pixels.h != 1080)) {
                SetWindowSizeInPixels(1920, 1080);
            }
#endif
            break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
            if (is_platform_init_successful) {
                ConfigureVSync(target_frame_rate);
            }
            break;
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
#ifdef PLATFORM_IOS
            SDL_GetWindowSizeInPixels(
                sdl3_window, &wnd_size_in_pixels.w, &wnd_size_in_pixels.h);
#else
            SetWindowSizeInPixels(wnd_size_in_pixels.w, wnd_size_in_pixels.h);
#endif
            break;
#ifndef PLATFORM_IOS
        case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: // the system may change it
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
            is_fullscreen = event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
            break;
        case SDL_EVENT_KEY_DOWN:
#ifndef PLATFORM_WEB
            // Esc in fullscreen leaves it; Esc in a window quits. A held
            // key repeats: only the press counts, or it quits right after.
            if (event.key.scancode == SDL_SCANCODE_ESCAPE &&
                !event.key.repeat) {
                if (is_fullscreen) {
                    SetFullScreen(false);
                } else {
                    SDL_SetAtomicInt(&quit_requested, 1);
                }
            }
#endif
            if (event.key.scancode == SDL_SCANCODE_F6) {
                debug_show_vram ^= 1;
            }
            if ((event.key.scancode == SDL_SCANCODE_F4 ||
                 event.key.scancode == SDL_SCANCODE_F11) &&
                !event.key.repeat) {
                SetFullScreen(!is_fullscreen);
            }
            break;
#endif
        default:
            break;
        }
    }
#ifndef PLATFORM_IOS
    if (Psyz_QuitRequested()) {
        QuitPlatform();
        exit(0);
    }
#endif
}

#endif // SDL3_COMMON_H
