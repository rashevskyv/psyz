#ifndef PSYZ_VIDEO_H
#define PSYZ_VIDEO_H

/**
 * @file video.h
 * @brief Window, display timing and frame presentation endpoints.
 */

#include <psyz/types.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Psyz_VideoSetResolution: reset draw area to its default behavior */
#define PSYZ_DEFAULT_RESOLUTION ((PsyzSize){0, 0})

/** Maximum accepted internal resolution multiplier */
#define PSYZ_INTERNAL_RES_MAX 8

/** Psyz_VideoSetInternalResolution: 1x in PS1 mode, display scale if native */
#define PSYZ_INTERNAL_RES_AUTO 0

#ifndef __PSP__
/**
 * Targets without this capability must:
 *   - Implement Psyz_VideoSetInternalResolution as no-op
 *   - Always return 1 for Psyz_VideoGetInternalResolution
 */
#define PSYZ_HAS_INTERNAL_RESOLUTION_SCALE
#endif

typedef enum {
    /**
     * Auto-detect use of driver VSync (default)
     * - Tests monitor refresh rate on initialization (adds ~30ms startup time)
     * - Uses driver VSync if monitor is detected between 57Hz-63Hz
     *   (±5% tolerance). This covers both 59.94Hz (NTSC) and 60Hz
     * - Uses manual limiter otherwise (144Hz, 165Hz, etc.)
     * - Balances performance and accuracy automatically
     */
    PSYZ_VSYNC_AUTO,

    /**
     * Always use driver VSync
     * Pros: Zero CPU overhead and no frame pacing on matching refresh rates
     * Cons: Game will run faster on high refresh monitors
     * Cons: Framerate always matches monitor exactly.
     *   On 60Hz monitor: runs at 60fps instead of NTSC 59.94fps
     *   causing ~1 second drift every ~16.7 minutes of gameplay
     * Real NTSC PSX hardware runs at 59.94Hz (60/1.001)
     *   PAL PSX hardware runs at exactly 50Hz
     * Best when combined with driver control panel frame rate limit
     * IMPORTANT: PAL games (50fps) will run at 60fps on 60Hz monitors without
     *   driver-level limiting, which is incorrect
     */
    PSYZ_VSYNC_ON,

    /**
     * Always use internal manual frame limiter
     * Pros: Precise 59.94fps (NTSC) / 50fps (PAL) matching real hardware
     * Pros: Safe for VRR displays
     * Pros: Consistent timing across all monitor refresh rates
     * Cons: ~6% CPU usage on one core (1ms busy-wait per frame for precision)
     * Cons: May have minor frame pacing variance on non-VRR displays
     */
    PSYZ_VSYNC_OFF,

    /**
     * Disable both driver VSync and the internal frame limiter.
     * Most games will be unplayable with this option, but it's useful for:
     *   - Adapting game on variable framerate using a deltaTime.
     *   - Reproduce gameplay with simulatd input on CI at high speed.
     *   - Measure frame time end-to-end and if game is CPU or GPU bound.
     */
    PSYZ_VSYNC_LIMITLESS,
} PsyzVsyncMode;

typedef enum {
    PSYZ_DITHER_AUTO, /**< let the game decide whether to dither (default) */
    PSYZ_DITHER_OFF,  /**< force dithering always off */
} PsyzDitherMode;

typedef enum {
    PSYZ_ASPECT_DISPLAY, /**< aspect from PS1 H/V display ranges (default) */
    PSYZ_ASPECT_SQUARE,  /**< 1:1 from framebuffer (pixel-perfect) */
} PsyzAspectMode;

typedef struct {
    double last_frame_time_us;       /**< duration of last frame */
    double last_draw_time_us;        /**< render time excluding vsync wait */
    double target_frame_time_us;     /**< target frame time */
    unsigned long long total_frames; /**< total frames rendered */
    int using_driver_vsync;          /**< 1 for VSync, 0 for limiter */
} PsyzVideoStats;

typedef enum {
    PSYZ_ANCHOR_CENTER = 0,   /**< extra space split evenly (default) */
    PSYZ_ANCHOR_LEFT = 1,     /**< left edge, centered vertically */
    PSYZ_ANCHOR_TOP = 2,      /**< top edge, centered horizontally */
    PSYZ_ANCHOR_TOP_LEFT = 3, /**< top-left corner */
} PsyzAnchor;

/**
 * @brief Set the title of the game window
 *
 * Can also be set with psyz_title(<target> <str>) on CMakeLists
 *
 * @param str Window title string, truncated past 255 characters
 */
void Psyz_SetTitle(const char* str);

/**
 * @brief Get the current VSync mode
 *
 * @return current VSync mode
 */
PsyzVsyncMode Psyz_VideoGetVsyncMode(void);

/**
 * @brief Set VSync mode (default: AUTO)
 *
 * @param mode VSync mode to set
 * @return 0 on success, -1 if invalid mode
 */
int Psyz_VideoSetVsyncMode(PsyzVsyncMode mode);

/**
 * @brief Get the current dithering mode
 *
 * @return current dithering mode
 */
PsyzDitherMode Psyz_VideoGetDitheringMode(void);

/**
 * @brief Set dithering mode (default: AUTO)
 *
 * @param mode Dithering mode to set
 * @return 0 on success, -1 if invalid mode
 */
int Psyz_VideoSetDitheringMode(PsyzDitherMode mode);

/**
 * @brief Get the current aspect mode
 *
 * @return current aspect mode
 */
PsyzAspectMode Psyz_VideoGetAspectMode(void);

/**
 * @brief Select how the presented aspect ratio is determined
 *
 * DISPLAY: use the game horizontal/vertical display (display sync) ranges,
 *   so different game resolutions present at the intended physical proportions.
 *   This is the accurate and default behaviour, originally intended to control
 *   the beam range of a CRT display. This is not pixel-perfect.
 * SQUARE: present framebuffer pixels 1:1, ignoring sync ranges. This presents
 *   the game pixel-perfect to the display at the cost of intent-accuracy.
 *
 * @param mode Aspect mode to set
 * @return 0 on success, -1 if invalid mode
 */
int Psyz_VideoSetAspectMode(PsyzAspectMode mode);

/**
 * @brief Filter the present of the canvas linearly instead of nearest
 *
 * For a canvas that is scaled to a size it does not divide, such as a 512
 * wide frame shown at 4:3: the uneven columns of nearest look broken.
 *
 * @param on non-zero for linear, zero for nearest (the default)
 */
void Psyz_VideoSetLinearPresent(int on);

/**
 * @brief Screen shader of the present, 0 (the default) for none
 *
 * The finished picture is drawn to the window through one retro shader:
 * 1 scanlines, 2 LCD grid, 3 CRT zfast, 4 CRT Easymode, 5 CRT Geom,
 * PSYZ_SHADER_PRESET the RetroArch preset of Psyz_ShaderPreset.
 * Late passes and the overlay stay on top, unfiltered. HD art is drawn at
 * the game's resolution while a shader is on. Read at each present, so a
 * change acts at once. sdl3_gl only; sdl3_gpu ignores it.
 */
extern int Psyz_Shader;

/**
 * @brief Bend of the CRT Geom shader in percent, 100 by default, 0 is flat
 */
extern int Psyz_ShaderCurve;

/**
 * @brief Non-zero: the window is 1920x1080, also on a handheld Switch
 *
 * Set before the window exists (a speed test argument). The system scales
 * the picture down to the panel. Fullscreen stays off. SDL3 backends.
 */
extern int Psyz_Front1080;

/**
 * @brief Non-zero while a screen shader draws the present (sdl3_gl only)
 */
int Psyz_ShaderOn(void);

/**
 * @brief The value of Psyz_Shader that runs the RetroArch preset
 */
#define PSYZ_SHADER_PRESET 6

/**
 * @brief A "#pragma parameter" of a preset's shaders; value is writable
 */
typedef struct {
    char id[64];
    char desc[64];
    float value, def, min, max, step;
} PsyzShaderParam;

/**
 * @brief The RetroArch .glslp preset of PSYZ_SHADER_PRESET (sdl3_gl only)
 *
 * The strings are copied. second runs on top of first, "" for none. params is
 * "ID=value;ID=value", laid over the preset's own values after a load. The
 * load runs at the next present; "" as first: nothing to run.
 */
void Psyz_ShaderPreset(
    const char* first, const char* second, const char* params);

/** @brief Parameters of the loaded preset */
int Psyz_ShaderParamCount(void);

/** @brief Parameter i, NULL outside 0..count-1 */
PsyzShaderParam* Psyz_ShaderParam(int i);

/** @brief Why the preset does not run; "" when it runs or is not loaded yet */
const char* Psyz_ShaderError(void);

/**
 * @brief Do not use the HD files whose names begin with one of the prefixes
 *
 * Their rects show the stock VRAM pixels. It holds for files added later too.
 * The list is kept, not copied: it must stay valid. n = 0 hides nothing.
 */
void Psyz_HdTexHide(const char* const* prefixes, int n);

/**
 * @brief HD files whose name starts with one of the prefixes are drawn after
 * a built-in screen shader, at the window resolution, bent with it
 *
 * The same rules for the list as Psyz_HdTexHide. Not with a preset.
 */
void Psyz_HdTexAfterShader(const char* const* prefixes, int n);

/**
 * @brief 1 when such files are drawn after the shader now: a built-in shader
 * that can carry them runs and the view draws over the picture
 */
int Psyz_HdTexAfterShaderOn(void);

/**
 * @brief Keep the shown frame: VSync(0) does not present while this is on
 *
 * For a game that runs many frames of logic in a row with nothing to show
 * (a state rewind that replays input). Events are still polled.
 *
 * @param on non-zero to skip the present, zero to present (the default)
 */
void Psyz_VideoSkipPresent(int on);

/**
 * @brief Enter or leave borderless desktop fullscreen
 *
 * Before the window is shown the value waits and is applied on the show.
 * F4 and F11 toggle it; Esc leaves it. Does nothing on iOS.
 *
 * @param on non-zero for fullscreen
 */
void Psyz_VideoSetFullscreen(int on);

/**
 * @brief Get the fullscreen state (a waiting value counts)
 *
 * @return non-zero in fullscreen
 */
int Psyz_VideoGetFullscreen(void);

/**
 * @brief Physical display size in pixels
 *
 * - PC: either the window size, or the value set in Psyz_VideoSimulateDisplay
 * - PSP: always 480x272
 *
 * @return display size in pixels
 */
PsyzSize Psyz_VideoGetDisplaySize(void);

/**
 * @brief Mock custom display size to emulate a specific console
 *
 * PC shows the simulated display scaled inside the window. Useful when testing
 * a game on different resolutions without targeting a specific console.
 * PSYZ_VIDEO_DISPLAY env var can also be used (e.g. 480x272).
 * Set size to 0x0 to reset to the default behavior.
 *
 * @param size display size in pixels
 * @return 0 on success, -1 if invalid or not supported
 */
int Psyz_VideoSimulateDisplay(PsyzSize size);

/**
 * @brief Fix the integer scale of the custom output resolution
 *
 * With a scale, the canvas is exactly the Psyz_VideoSetResolution size divided
 * by the scale in both axes. A framebuffer that does not fit at that scale
 * uses the largest scale that fits. 0 (default) always uses the largest one.
 * Only the SDL3 backends implement it.
 *
 * @return 0 on success, -1 if negative
 */
int Psyz_VideoSetScale(int scale);

/**
 * @brief Framebuffer rows that a fixed scale must show
 *
 * With Psyz_VideoSetScale, only the rows y0..y1-1 must fit at that scale. A
 * canvas shorter than the framebuffer is then centred on these rows and the
 * other rows may fall outside it. y0 == y1 (default): every row must fit.
 * Only the SDL3 backends implement it.
 *
 * @return 0 on success, -1 if y1 < y0
 */
int Psyz_VideoSetKeepRows(int y0, int y1);

/**
 * @brief Set a custom output resolution
 *
 * Psyz_VideoSetResolution(Psyz_VideoGetDisplaySize()) will effectively match
 * the game's resolution with the native display. Setting anything higher is
 * undefined behavior. Setting a resolution smaller than the display will give
 * black bars around the output image. Setting a size of 0x0 will revert to its
 * default behavior.
 *
 * @return 0 on success, -1 on invalid size or when the target cannot do it
 */
int Psyz_VideoSetResolution(PsyzSize size);

/**
 * @brief Choose where the PS1 framebuffer sits inside the canvas
 *
 * @return 0 on success, -1 if invalid
 */
int Psyz_VideoSetAnchor(PsyzAnchor anchor);

/** @brief Get the current anchor */
PsyzAnchor Psyz_VideoGetAnchor(void);

/**
 * @brief Visible canvas in game coordinates, the framebuffer top-left is 0,0
 *
 * This is the function you want to use to adjust your game based on the
 * display resolution of the targeted window or console. The returned value has
 * the coordinates of what parts of the game will be rendered in relation of
 * the chosen anchor. Resolution and aspect ratio are also evaluated.

 * Examples:
 * - Game resolution 320x240
 *   Display         480x272
 *   Resolution set  480x272
 *   Anchor          Center
 *   Aspect ratio    Display
 *   Draw area is:   -80,-16,400,256
 * - Game resolution 320x240
 *   Display         480x272
 *   Resolution set  400x240
 *   Anchor          TopLeft         <--- top-left anchor allows you to avoid
 *   Aspect ratio    Display              working on negative coordinates, so
 *   Draw area is:   0,0,400,240          sx,sy will start from 0.
 * - Game resolution 256x240
 *   Display         480x272
 *   Resolution set  480x240
 *   Anchor          Center
 *   Aspect ratio    Display         <--- at 256x240, draw area is 384x240
 *   Draw area is:   -64,0,320,240        due to the aspect ratio correction.
 * - Game resolution 256x240
 *   Display         480x272
 *   Resolution set  480x240
 *   Anchor          Center
 *   Aspect ratio    Square          <--- Square match display resolution, but
 *   Draw area is:   -112,0,368,240       aspect ratio will look different.
 */
PsyzRect Psyz_VideoGetDrawArea(void);

/**
 * @brief Where the draw area lands on the display, in display pixels
 *
 * Together with Psyz_VideoGetDrawArea() it maps a window or touch position
 * to game coordinates. SDL3 backends only.
 */
PsyzRect Psyz_VideoGetPresentArea(void);

/**
 * @brief Set the internal rendering resolution multiplier (default: AUTO)
 *
 * Internally multiplies horizontal and vertical resolution, giving 3D
 * geometry more sub-pixel precision (smoother edges, less shimmer).
 * Safe to call at runtime; the change applies on the next presented frame
 * without needing to restart the game.
 *
 * A target may define PSYZ_HAS_INTERNAL_RESOLUTION_SCALE if the internal
 * resolution multiplier is supported. This is useful to hide or remove any
 * scaling functionality from the front-end / UI.
 *
 * @param multiplier PSYZ_INTERNAL_RES_AUTO, or 1 to PSYZ_INTERNAL_RES_MAX
 * @return 0 on success, -1 if multiplier > PSYZ_INTERNAL_RES_MAX
 */
int Psyz_VideoSetInternalResolution(unsigned multiplier);

/**
 * @brief Get the current internal resolution multiplier
 *
 * @return current multiplier (>= 1)
 */
unsigned Psyz_VideoGetInternalResolution(void);

/**
 * @brief Synchronize with vertical blank
 *
 * Synchronize with the refresh rate mode set in Psyz_VideoSetVsyncMode.
 * The interface is very similar to libetc VSync.
 *
 * @param mode Synchronization mode:
 *             - 0: Present and wait for the next vertical blank
 *             - 1: Return immediately (non-blocking)
 *             - n > 1: Present and wait until n vertical blanks have
 *               passed since the previous blocking call
 *             - Negative: Return immediately (non-blocking)
 * @return Simulates the SDK VSync return values as closely as possible.
 */
int Psyz_VideoVSync(int mode);

/**
 * @brief Get frame timing statistics
 *
 * @param stats Output structure to fill
 * @return 0 on success, -1 if stats is NULL or platform not initialized
 */
int Psyz_VideoStats(PsyzVideoStats* stats);

/**
 * @brief Get frame output as a byte array
 *
 * This function is very slow.
 *
 * @param w Output frame width
 * @param h Output frame height
 * @return NULL on failure, or RGB888 buffer to be destroyed with free(ptr)
 */
unsigned char* Psyz_VideoAllocCapturedFrame(int* w, int* h);

/**
 * @brief Dump the whole video memory plane as RGB888
 *
 * @param w Output VRAM width
 * @param h Output VRAM height
 * @return NULL on failure, or RGB888 buffer to be destroyed with free(ptr)
 */
unsigned char* Psyz_VideoAllocVramDump(int* w, int* h);

/**
 * @brief Index the HD texture PNG files of a folder (sdl3_gl only)
 *
 * Name: <text>__<x>_<y>_<w>x<h>_<bpp>_<hash8>[_c<clut8>].png, the rect in
 * VRAM halfwords, hash and clut FNV-1a 32 of the rect rows and CLUT words.
 * A primitive that samples inside the rect while it holds that content
 * draws the PNG. A key found in an earlier folder wins. Free text that ends
 * in "_169" marks a file for a wide canvas only: there it wins over the
 * plain file of the same key, elsewhere it is not used.
 *
 * @return number of files added
 */
int Psyz_HdTexAddDir(const char* dir);

/** @brief a picture file whose bytes are already in memory */
typedef struct {
    const char* name; /**< file name, the same scheme as in a folder */
    const void* data;
    size_t size;
} PsyzHdMemFile;

/**
 * @brief Psyz_HdTexAddDir for files linked into the program
 *
 * The bytes (PNG or .hdt) are read in place, never copied; they must stay
 * valid for the whole run. Same order rule: earlier calls win.
 *
 * @param label  a name for the log and for the file paths
 * @return number of files added
 */
int Psyz_HdTexAddMem(const char* label, const PsyzHdMemFile* files, int count);

/**
 * @brief Psyz_HdTexAddDir for gameplay pictures (an experiment)
 *
 * The rects of these files match under Psyz_HdTexEnable(2) too, and draw in
 * the canvas (which then goes to the output resolution), not over it.
 */
int Psyz_HdTexAddPlayDir(const char* dir);

/**
 * @brief Size of the HD PNG for a VRAM rect with its current content
 *
 * The rect must be the one in the file name. Any PNG size up to 2048 maps
 * to the whole rect, so a caller can draw a wider picture (16:9) wider.
 *
 * @return 1 and the PNG size in tw, th; 0 when no file is loaded for it
 */
int Psyz_HdTexSize(int x, int y, int w, int h, int bpp, int* tw, int* th);

/**
 * @brief Switch the HD lookup per primitive on or off (on at start)
 *
 * Off: no primitive looks for an HD file, so no hash and no miss log. The
 * CPU copy of VRAM stays current, so the files match again when it is back
 * on. The dump (Psyz_HdTexDump) still runs.
 * 2: only the rects of Psyz_HdTexAllow, drawn at the current internal
 * resolution (no forced output resolution for the frame).
 */
void Psyz_HdTexEnable(int on);

/**
 * @brief Add a rect (VRAM halfwords and bpp, as in the file name) to the
 * allow-list of Psyz_HdTexEnable(2). The PNGs of the allowed rects are
 * released when none of them was drawn for 600 frames. Returns 0 when the
 * list (16) is full.
 */
int Psyz_HdTexAllow(int x, int y, int w, int h, int bpp);

/**
 * @brief Draw this frame and the next at the output resolution, as a frame
 * with an HD primitive does in menus: a polygon shows no stairs of a lower
 * internal resolution. Call it every frame it is needed.
 */
void Psyz_HdTexHoldRes(void);

/**
 * @brief HD statistics: on, every 120 frames a "[hd] stats" line on stderr
 * (frame, work, GPU wait times; flushes, HD primitives, loads, evictions).
 */
void Psyz_HdTexStats(int on);

/**
 * @brief The HD draws and uploads of the last frame; returns the stats flag.
 */
int Psyz_HdTexGetStats(int* draws, int* uploads);

/**
 * @brief Write the sampled VRAM rects as PNG files named by their key
 *
 * @param dir output folder, NULL to stop
 * @return 0 on success
 */
int Psyz_HdTexDump(const char* dir);

/**
 * @brief Keep the whole wide canvas of a framebuffer for a VRAM copy of it
 *
 * Call right after MoveImage copied the framebuffer at fb_x, fb_y to the
 * 16-bit rect x, y, w, h. Until the next write into that rect, a 16-bit
 * primitive that samples inside it draws the kept canvas instead, the
 * framebuffer coordinates stretched over the whole canvas (sdl3_gl only).
 *
 * @return 1 when kept; 0 outside a wide view, nothing changes then
 */
int Psyz_VideoKeepCanvas(int fb_x, int fb_y, int x, int y, int w, int h);

/**
 * @brief Darken mode for semi-transparent untextured polygons
 *
 * While on, such a polygon multiplies what is under it by 1 - r / 255,
 * with r the red value of its (Gouraud) vertex colour. Green, blue and the
 * semi-transparency mode do nothing. A Gouraud quad so gives a smooth,
 * hue-keeping shade, which no PS1 blend mode can. Call it from a GP0
 * command handler (Psyz_GpuRegisterCommandHandler) to order it in an
 * ordering table (sdl3_gl only).
 *
 * @return 1
 */
int Psyz_VideoSetDarken(int on);

/**
 * @brief Keep a picture of the port in slot 0..2 (sdl3_gl only)
 *
 * w x h RGBA8 rows with no padding, colours premultiplied by alpha.
 *
 * @return 1, or 0 when there is no window or the GPU refused it
 */
int Psyz_VideoSetPicture(int slot, const void* rgba, int w, int h);

/**
 * @brief Draw a picture of Psyz_VideoSetPicture (sdl3_gl only)
 *
 * Call it from a GP0 command handler to order it in an ordering table.
 *
 * @param rect x0, y0, x1, y1 of the quad, in draw coordinates
 * @param map origin (relative to rect x0, y0) and size of the whole picture
 * @return 1 when drawn
 */
int Psyz_VideoDrawPicture(int slot, const short rect[4], const float map[4]);

/**
 * @brief What a canvas pass draws with (sdl3_gl only)
 */
typedef struct {
    unsigned scene;  /**< texture: the canvas before the pass, row 0 is top */
    unsigned target; /**< framebuffer to draw on: the canvas itself */
    int w, h, res;   /**< canvas in game px, canvas px in a game px */
    int x, y;        /**< game px of the canvas where draw coordinate 0,0 is */
    int clip[4];     /**< x, y, w, h in game px of the canvas: the draw area */
} PsyzCanvasPass;

/**
 * @brief Run the caller's GL over the canvas, in the order of the frame
 *
 * Call it from a GP0 command handler. draw starts with the target bound, the
 * viewport on the canvas, the scissor on the draw area and blending off. It
 * may change the program, the VAO, the framebuffer, the viewport, the scissor
 * box and the textures of units 1 and up. It must not change the blend
 * function, the blend equation or the colour mask, and must leave no pixel
 * unpack buffer and no unpack row length or skip set.
 *
 * @return 1 when drawn; 0 without a native canvas or in a late pass
 */
int Psyz_VideoCanvasPass(
    void (*draw)(const PsyzCanvasPass* pass, void* user), void* user);

/**
 * @brief Late pass: primitives drawn over the presented frame only
 *
 * While on, primitives never reach VRAM or the wide canvas. The present
 * draws them over the frame of their draw area, after the HD pictures, so
 * nothing covers them. They stay for every present of that area and go at
 * the next write into it. Use it for a port overlay drawn after the game
 * ordering table. It draws the queued GPU work first (Psyz_GpuExeque), so
 * the switch keeps its place between two DrawOTag calls (sdl3_gl only).
 *
 * @return 1; 0 without a window, nothing changes then
 */
int Psyz_VideoSetLate(int on);

/**
 * @brief Late pass in display space: an overlay at a fixed screen layout
 *
 * Call it after Psyz_VideoSetLate(1). The primitives after it are in units
 * of scale display pixels, unit (0, 0) at display pixel (x, y), whatever
 * the frame, its canvas, its scale or the internal resolution. The present
 * draws them over the whole display (the window, or the fit of a simulated
 * display in it), with no clip. The latest screen pass replaces the
 * previous one, even when empty. Coordinates stay signed 11-bit.
 * Psyz_VideoSetLate ends it (sdl3_gl only).
 *
 * @return 1; 0 outside a late pass, nothing changes then
 */
int Psyz_VideoSetLateScreen(int scale, int x, int y);

/** Passes of Psyz_PresentTimes.gpu_us, in frame order */
typedef enum {
    PSYZ_GPU_GAME,    /**< end of a present to Psyz_GpuKick: may hold idle */
    PSYZ_GPU_PICTURE, /**< the blit or screen shader, HD over, late pass */
    PSYZ_GPU_MAP,     /**< the underlay */
    PSYZ_GPU_REST,    /**< screen late pass and overlay */
    PSYZ_GPU_PASSES
} PsyzGpuPass;

/**
 * @brief Non-zero (default): the fast VRAM paths
 *
 * Small VRAM and canvas uploads are GL_POINTS draws, a LoadImage of pixels
 * that VRAM already holds is skipped, and a StoreImage of an area that the GPU
 * did not write is read from the CPU copy. 0: none of the three. Can change
 * between frames. sdl3_gl only.
 */
extern int Psyz_FastVram;
/** @brief The self-check of the point uploads: "ok", "not run" or the fault */
const char* Psyz_PointUploadsCheck(void);

/**
 * @brief What the presents did since the previous Psyz_PresentTimes call
 *
 * Times in microseconds of CPU time, summed over those presents (a game frame
 * has none, one or several). The fields from gpu_timer on are the state of
 * the last present.
 */
typedef struct {
    unsigned presents;
    float acquire_us;  /**< the first call on the window */
    float picture_us;  /**< blit or screen shader, HD over, late pass */
    float underlay_us;
    float overlay_us;
    float finish_us;   /**< glFinish */
    float swap_us;
    float limit_us;    /**< frame limiter sleeps */
    float events_us;   /**< the event pump of VSync() */
    float input_us;    /**< first pad read to the end of the swap, 0: none */
    float load_us;     /**< Draw_LoadImage */
    float load_convert_us; /**< of load_us: 5551 to 8888 */
    float load_vram_us;    /**< of load_us: the upload to VRAM */
    float load_canvas_us;  /**< of load_us: the uploads to the canvases */
    float load_other_us;   /**< of load_us: the rest, syncs included */
    unsigned load_points; /**< per target: uploads by points */
    unsigned load_direct; /**< per target: uploads by glTexSubImage2D */
    unsigned load_same;   /**< LoadImage calls that VRAM already held */
    unsigned stores_ram;  /**< StoreImage calls read from the CPU copy */
    float buffer_us;   /**< glBufferSubData of the flushes */
    float sync_us;     /**< blocked in Draw_ExequeSync */
    unsigned loads, load_bytes, flushes;
    float store_us;    /**< time in StoreImage (VRAM readbacks) */
    unsigned stores;   /**< StoreImage calls */
    float gpu_us[PSYZ_GPU_PASSES];  /**< sum of the results that came in */
    unsigned gpu_n[PSYZ_GPU_PASSES]; /**< how many; they lag some frames */
    int gpu_timer;   /**< 0 none, 1 timer query, 2 serial glFinish samples */
    int gpu_barrier; /**< Switch: glMemoryBarrier found */
    float gpu_ratio; /**< wall time / query time, from the calibration */
    float gpu_measured; /**< calibration wall/query; used only if 0.5..4 */
    int finish;      /**< 1: glFinish ran before the swap */
    int internal_res, canvas_w, canvas_h, window_w, window_h;
    int shader; /**< Psyz_Shader, 0 when no shader draws */
    const char* gl_renderer;
    const char* gl_version;
} PsyzPresentTimes;

void Psyz_PresentTimes(PsyzPresentTimes* out);

/**
 * @brief Time in VSync() after its callback since the previous call, in
 * microseconds: the pad poll, and the kernel VBlank (VSyncHandler, sound)
 */
void Psyz_VSyncTimes(unsigned* pads_us, unsigned* vblank_us);

/**
 * @brief glFinish before the swap (default on)
 *
 * Off takes effect on the Switch only, and only under driver VSync: a run
 * without a limit (replay, rewind) needs the glFinish.
 */
void Psyz_VideoSetFinish(bool on);

/**
 * @brief GPU time of the passes: 0 off, 1 timer queries, 2 also sampled
 * glFinish pairs where the driver has no timer (a benchmark)
 */
void Psyz_GpuTimers(bool on);

/**
 * @brief Measure the timer query against the wall clock, once
 *
 * Draws into an own texture for at least 20 ms and leaves the GL state as it
 * was. Needs the window; does nothing without a timer query.
 */
void Psyz_GpuTimerCalibrate(void);

#ifdef __cplusplus
}
#endif

#endif
