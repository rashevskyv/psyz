#include <psyz.h>
#include <psyz/overlay.h>
#include <psyz/overlay_sdl3_gl.h>
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stddef.h>
#include <libetc.h>
#include "../internal.h"
#include <SDL3/SDL.h>
#if defined(__EMSCRIPTEN__) || defined(__SWITCH__)
#include <GLES3/gl3.h>
#elif defined(_MSC_VER) || defined(__MINGW32__) || defined(__APPLE__)
#include "glad/glad.h"
#else
#include <SDL3/SDL_opengl.h>
#include <GLES3/gl3.h>
#endif

#ifdef _MSC_VER
#define ALIGNAS(n) __declspec(align(n))
#else
#include <stdalign.h>
#define ALIGNAS(n) alignas(n)
#endif

#include "sdl3_common.h"
#include "sdl3_draw.h"
#include "rgb24.h"
static bool Fx_Active(void); // the screen shader, hdtex.h asks
static bool Fx_Carries(void); // and if HD pictures can be drawn over it
#include "hdtex.h"

static PsyzPresentTimes pt; // what Psyz_PresentTimes reads and clears
static bool want_finish = true; // Psyz_VideoSetFinish

static float Pt_Us(Uint64 from) {
    return (float)GetElapsedMicroseconds(from, SDL_GetPerformanceCounter());
}

void Psyz_VideoSetFinish(bool on) { want_finish = on; }

void Psyz_PresentTimes(PsyzPresentTimes* out) {
    pt.limit_us = (float)GetElapsedMicroseconds(0, pt_limit);
    pt.events_us = (float)GetElapsedMicroseconds(0, pt_events);
    *out = pt;
    memset(&pt, 0, offsetof(PsyzPresentTimes, gpu_timer));
    pt_limit = pt_events = 0;
}

// Psyz_HdTexEnable(2): each HD primitive of the frame is drawn again at
// present, into the window at the output resolution, over the canvas (which
// keeps its own resolution, so the PNG would lose its pixels there).
// The game draws one framebuffer while the other is shown: an entry stays
// for every present of its own framebuffer (VSync(2) presents it twice) and
// goes at the next draw into that framebuffer.
// 192: the stage-name dissolve draws 80 one-row strips of one HD picture,
// kept for both framebuffers
#define HD_OVER_MAX 192
static struct HdOver {
    Vertex v[4];
    unsigned short idx[6];
    int ni, fb;
    int x0, y0, x1, y1; // VRAM box
    float offset[2], half[2], target[2];
    HdDraw hd;
    bool hidden, shown;
    bool add; // additive: drawn at present only, never hidden
    // over a screen shader: not in the canvas until a primitive covers it,
    // then drawn there with these
    bool shade;
    float sub[2];
    SDL_Rect clip; // canvas pixels
} hd_over[HD_OVER_MAX];
static int hd_over_count, hd_over_hidden_logs;
static bool hd_over_full_logged;
static void Hd_OverToCanvas(const struct HdOver* o);
static void Hd_OverKeep(int fb);
// the box of the entries of framebuffer fb that a primitive can still hide, or
// a bigger one. Each new entry must set stale; the other changes only shrink it
static struct {
    int fb, x0, y0, x1, y1;
    bool stale;
} hd_live = {.stale = true};

// a new frame in framebuffer fb: the entries shown from it go
// semi-transparent B+F or B+F/4 (abr 1 or 3): the canvas copy and the
// present copy would add twice, so it goes to the present only; adds commute
static bool Hd_OverAdditive(const Vertex* v) {
    return v->a == 0x80 && (v->t & 0x60) != 0x00 && (v->t & 0x60) != 0x40;
}

static void Hd_OverDropShown(int fb) {
    int n = 0;
    for (int i = 0; i < hd_over_count; i++) {
        if (hd_over[i].fb != fb || !hd_over[i].shown) {
            hd_over[n++] = hd_over[i];
        }
    }
    hd_over_count = n;
    hd_live.stale = true;
}

// Psyz_VideoSetLate: a late pass never reaches VRAM or a canvas. Its
// batches go to a page that the present draws over the frame and over the
// hd_over pictures. A page stays for every present of its draw area
// (VSync(2) presents twice) and goes at the next write into that area.
#define LATE_PAGES 2
#define LATE_BATCHES 64
// one upload of a page must fit the u16 indices of the stream buffer, and
// index 0xFFFF restarts a primitive in WebGL2
#define LATE_VERTICES (4 * 16384 - 1)
#define LATE_INDICES (6 * 16384)
static struct LatePage {
    SDL_Rect area; // the VRAM draw area of the pass
    bool shown;
    int nb, nv, ni;
    struct LateBatch {
        int fb; // the canvas, or -1 for a VRAM present
        SDL_Rect clip; // canvas or VRAM pixels
        int x, y;      // the draw offset in the same pixels
        float grid;
        int scale; // > 0: a screen batch, x, y its origin in display pixels
        int v0, nv, i0, ni;
    } b[LATE_BATCHES];
    Vertex v[LATE_VERTICES];
    unsigned short i[LATE_INDICES]; // page-local: into v
} late_pages[LATE_PAGES];
static struct LatePage* late_cur;
static struct LatePage* late_screen; // the most recently submitted overlay
static int late_scale, late_x, late_y; // Psyz_VideoSetLateScreen
static bool late_full_logged;

static void Late_Reset(struct LatePage* pg) {
    pg->shown = false;
    pg->nb = pg->nv = pg->ni = 0;
}

// a write into r: the shown late pages there go
static void Late_DropShown(SDL_Rect r) {
    for (int k = 0; k < LATE_PAGES; k++) {
        if (late_pages[k].shown &&
            SDL_HasRectIntersection(&late_pages[k].area, &r)) {
            Late_Reset(&late_pages[k]);
        }
    }
}
static bool display_rgb24;
static GLuint rgb24_texture, rgb24_fbo;
static bool rgb24_dirty = true;

// selected at runtime based on the active GL profile; the shader bodies are
// shared and must stay legal in both GLSL 330 core and GLSL ES 3.00 (the
// latter has no implicit int-to-float conversions)
static const char shader_prologue_core[] = {"#version 330 core\n"};
static const char shader_prologue_es[] = {
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "precision highp sampler2D;\n"};

static const char vertex_shader_body[] = {
    "layout(location = 0) in vec2 pos;\n"
    "layout(location = 1) in vec4 tex;\n"
    "layout(location = 2) in vec4 color;\n"
    "layout(location = 3) in vec4 twin;\n"
    "uniform vec2 resolution;\n"
    "uniform vec2 drawOffset, halfPixel, targetSize;\n"
    "uniform float flipY;\n" // -1: Hd_DrawOver into the window
    "out vec4 vertexColor;\n"
    "out vec2 rawUV;\n"
    "out vec2 hdUV;\n" // the unshifted UV, for the HD texture
    "flat out uint tpage;\n"
    "flat out uint clut;\n"
    // Pre-computed pixel shader parameters
    "flat out uint textureMode;\n"  // 0=untextured, 1=16-bit, 2=indexed
    "flat out uint subPixelMask;\n" // Sub-pixel mask (8-bit:1, 4-bit:3)
    "flat out uint texelShift;\n"   // Right shift for texel X
    "flat out uint indexShift;\n"   // Shift for index extraction
    "flat out uint indexMask;\n"    // Mask for color index
    "flat out uint dither;\n"       // 1 when this primitive dithers
    "flat out ivec2 pageBase;\n"    // texture page origin, in VRAM pixels
    "flat out uvec4 texWindow;\n"   // GP0(E2h) as {and.xy, or.zw}
    "\n"
    "void main() {\n"
    // polygons move their PS1 integer coords onto the pixel centres, while
    // 1:1 sprites keep their position and step their UVs back instead
    "    vec2 shift = (uint(tex.w) & 0x2000u) != 0u ? halfPixel : vec2(0.0);\n"
    "    float x = ((pos.x + drawOffset.x + shift.x) / (targetSize.x / 2.0)) - "
    "1.0;\n"
    "    float y = ((pos.y + drawOffset.y + shift.y) / (targetSize.y / 2.0)) - "
    "1.0;\n"
    "    gl_Position = vec4(x, y * flipY, 0.0, 1.0);\n"
    // gouraud colors
    "    vertexColor = color;\n"
    // select the right texture coords based on the tpage
    "    clut = uint(tex.z);\n"
    "    uint texWord = uint(tex.w);\n"
    "    tpage = texWord & 0x21FFu;\n" // 0x2000: a polygon
    "    dither = (texWord & 0x4000u) != 0u ? 1u : 0u;\n"
    "    rawUV = tex.xy + shift - halfPixel;\n"
    "    hdUV = tex.xy;\n"
    // Determine texture mode and pre-compute parameters
    "    subPixelMask = 0u;\n"
    "    texelShift = 0u;\n"
    "    indexShift = 0u;\n"
    "    indexMask = 0u;\n"
    "    if ((texWord & 0x8000u) != 0u) {\n"
    "        textureMode = 0u;\n" // untextured
    "    } else if ((tpage & 0x180u) >= 0x100u) {\n"
    "        textureMode = 1u;\n" // 16-bit direct
    "        vertexColor.rgb *= 2.0;\n"
    "    } else {\n"
    "        textureMode = 2u;\n" // indexed
    "        vertexColor.rgb *= 2.0;\n"
    "        if ((tpage & 0x80u) != 0u) {\n" // 8-bit indexed
    "            subPixelMask = 1u;\n"
    "            texelShift = 1u;\n"
    "            indexShift = 8u;\n"
    "            indexMask = 0xFFu;\n"
    "        } else {\n" // 4-bit indexed
    "            subPixelMask = 3u;\n"
    "            texelShift = 2u;\n"
    "            indexShift = 4u;\n"
    "            indexMask = 0xFu;\n"
    "        }\n"
    "    }\n"
    "    pageBase = ivec2(int((tpage % 32u) % 16u) * 64,\n"
    "                     int((tpage % 32u) / 16u) * 256);\n"
    "    texWindow = uvec4(twin);\n"
    "}\n"};

static const char fragment_shader_body[] = {
    "in vec4 vertexColor;\n"
    "in vec2 rawUV;\n"
    "out vec4 FragColor;\n"
    "flat in uint clut;\n"
    "flat in uint tpage;\n"
    "#ifdef FLAT\n" // flat_shader: the compiler leaves out the texel path
    "const uint textureMode = 0u;\n"
    "const int hdOn = 0;\n"
    "#else\n"
    "flat in uint textureMode;\n"
    "uniform int hdOn;\n" // 1: HD primitive, 2: 16-bit texels from texHd
    "#endif\n"
    "flat in uint subPixelMask;\n"
    "flat in uint texelShift;\n"
    "flat in uint indexShift;\n"
    "flat in uint indexMask;\n"
    "flat in uint dither;\n"
    "flat in ivec2 pageBase;\n"
    "flat in uvec4 texWindow;\n"
    "uniform sampler2D texVram;\n"
    "uniform vec2 subGrid;\n" // target pixels per PS1 pixel, 1 = no snap
    "in vec2 hdUV;\n"
    "uniform sampler2D texHd;\n" // the PNG of an HD primitive, unit 1
    "uniform vec4 hdMap;\n"   // HD rect origin and size, in page texels
    "uniform vec4 hdClamp;\n" // primitive UV box, in PNG coordinates
    "uniform float hdBias;\n" // mip bias, below 0 is sharper
    "\n"
    "vec2 psxUV;\n"
    "uvec2 resolveTexel() {\n"
    "    vec2 uv = psxUV + 1.0 / 512.0;\n"
    "    uvec2 texel = uvec2(clamp(floor(uv), vec2(0.0), vec2(255.0)));\n"
    "    return (texel & texWindow.xy) | texWindow.zw;\n"
    "}\n"
    "\n"
    "uint rgb5551ToU16(vec4 c) {\n"
    "    uint r = uint(c.r * 31.0 + 0.5);\n"
    "    uint g = uint(c.g * 31.0 + 0.5);\n"
    "    uint b = uint(c.b * 31.0 + 0.5);\n"
    "    uint a = uint(c.a + 0.5);\n"
    "    return r | (g << 5u) | (b << 10u) | (a << 15u);\n"
    "}\n"
    "const mat4 ditherMatrix = mat4("
    "    -4.0, +0.0, -3.0, +1.0,"
    "    +2.0, -2.0, +3.0, -1.0,"
    "    -3.0, +1.0, -4.0, +0.0,"
    "    +3.0, -1.0, +2.0, -2.0);\n"
    "vec3 applyDither(vec3 c) {\n"
    "    if (dither == 0u) return c;\n"
    "    int dx = int(gl_FragCoord.x) & 3;\n"
    "    int dy = int(gl_FragCoord.y) & 3;\n"
    "    float off = ditherMatrix[dy][dx];\n"
    "    vec3 c8 = c * 255.0 + off;\n"
    "    vec3 c5 = clamp(floor(c8 / 8.0), 0.0, 31.0);\n"
    "    return c5 / 31.0;\n"
    "}\n"
    // pre-multiplied alpha output for GL_ONE, GL_ONE_MINUS_SRC_ALPHA blending
    "vec4 blend(vec3 c, bool semi) {\n"
    "    uint abr = (tpage & 0x60u) >> 5u;\n"
    "    return !semi       ? vec4(c, 1.0)\n"        // full opacity
    "           : abr == 0u ? vec4(c * 0.5, 0.5)\n"  // 50% blend
    "           : abr == 3u ? vec4(c * 0.25, 0.0)\n" // B + F/4
    "                       : vec4(c, 0.0);\n"       // B + F, B - F
    "}\n"
    "\n"
    "void main() {\n"
    // A PS1 pixel samples its UV at its own corner. A mirrored polygon (UV
    // falling to the right or down) is on a texel edge there: 1x takes the
    // texel above it, the other sub-pixels of a higher internal resolution
    // took the one below, so flipped sprites moved by (n-1)/n pixel. A
    // falling UV of a pure mirror (no change on the other axis) moves up by
    // n-1 sub-pixel steps, less than one texel: each PS1 pixel corner texel
    // fills its PS1 pixel again. Rotated polygons and SPRT keep their UVs.
    "    vec2 ddx = dFdx(rawUV), ddy = dFdy(rawUV);\n"
    // sampled before any texel-dependent branch: mipmaps need derivatives
    "    vec4 hd = vec4(0.0);\n"
    "    vec3 hdRgb = vec3(0.0);\n"
    "    if (hdOn == 1) {\n"
    "        vec2 hp = (hdUV - hdMap.xy) / hdMap.zw;\n"
    // a texture window: the rect repeats (GL_REPEAT), smooth derivatives
    "        hd = hdClamp.x < 0.0\n"
    "                 ? textureGrad(texHd, mod(hdUV - hdMap.xy, hdMap.zw) /\n"
    "                                  hdMap.zw, dFdx(hp), dFdy(hp))\n"
    "                 : texture(texHd, clamp(hp, hdClamp.xy, hdClamp.zw),\n"
    "                           hdBias);\n"
    "        hdRgb = min(hd.rgb * vertexColor.rgb * (127.5 / 128.0),\n"
    "                    vec3(hd.a));\n"
    "    }\n"
    // Psyz_VideoSetDarken: the target times 1 - red, a smooth darkening
    "    if (vertexColor.a < 0.25) {\n"
    "        FragColor = vec4(0.0, 0.0, 0.0, vertexColor.r);\n"
    "        return;\n"
    "    }\n"
    // an opaque HD primitive needs no stock texel: most of the shader's cost on
    // the title and the file select at 1080p (Switch 1: 26 and 20 ms)
    "    if (hdOn == 1 && vertexColor.a >= 0.75) {\n"
    "        FragColor = vec4(hdRgb, hd.a);\n"
    "        return;\n"
    "    }\n"
    // untextured: PS1 uses color directly, truncated to 15-bit
    "    if (textureMode == 0u) {\n"
    "        vec3 col8 = floor(vertexColor.rgb * 255.0 + 0.5);\n"
    "        FragColor = blend(applyDither(dither != 0u\n"
    "                                          ? col8 / 255.0\n"
    "                                          : floor(col8 / 8.0) / 31.0),\n"
    "                          vertexColor.a < 0.75);\n"
    "        return;\n"
    "    }\n"
    "    vec2 mx = max(-ddx, 0.0), my = max(-ddy, 0.0);\n"
    "    vec2 sx = step(abs(ddy), abs(ddx) / 256.0) *\n"
    "              max(min((subGrid.x - 1.0) * mx, 1.0 - mx), 0.0);\n"
    "    vec2 sy = step(abs(ddx), abs(ddy) / 256.0) *\n"
    "              max(min((subGrid.y - 1.0) * my, 1.0 - my), 0.0);\n"
    "    bool polygon = (tpage & 0x2000u) != 0u;\n"
    "    psxUV = rawUV + (polygon ? sx + sy : vec2(0.0));\n"
    "    vec4 texColor;\n"
    "    if (textureMode == 1u) {\n" // 16-bit bitmap
    "        texColor =\n"
    "            hdOn == 2 ? textureLod(texHd, (vec2(pageBase) + hdUV -\n"
    "                                          hdMap.xy) / hdMap.zw, 0.0)\n"
    "                      : texelFetch(texVram,\n"
    "                                   pageBase + ivec2(resolveTexel()), 0);\n"
    "    } else {\n" // indexed
    "        ivec2 texel = ivec2(resolveTexel());\n"
    "        uint subPixel = uint(texel.x) & subPixelMask;\n"
    "        ivec2 texelPos =\n"
    "            pageBase + ivec2(texel.x >> texelShift, texel.y);\n"
    "        uint word16 = rgb5551ToU16(texelFetch(texVram, texelPos, 0));\n"
    "        uint colorIdx = (word16 >> (subPixel * indexShift)) & indexMask;\n"
    "        ivec2 clutBase = ivec2((clut % 64u) * 16u, clut / 64u);\n"
    "        texColor = texelFetch(texVram, clutBase + ivec2(colorIdx, 0), "
    "0);\n"
    "    }\n"
    // HD: PNG alpha replaces the 0000 texel test, the stock texel gives STP;
    // premultiplied PNG colour, vertex colour 0x80 = 1.0, no 5-bit steps
    "    if (hdOn == 1) {\n"
    "        bool semi = texColor.a > 0.0 || texColor == vec4(0, 0, 0, 0);\n"
    "        uint hdAbr = (tpage & 0x60u) >> 5u;\n"
    "        if (!semi) {\n"
    "            FragColor = vec4(hdRgb, hd.a);\n"
    "        } else if (hdAbr == 0u) {\n"
    "            FragColor = vec4(hdRgb * 0.5, hd.a * 0.5);\n"
    "        } else if (hdAbr == 1u) {\n"
    "            FragColor = vec4(hdRgb, 0.0);\n"
    "        } else {\n"
    "            FragColor = vec4(hdRgb * 0.25, 0.0);\n"
    "        }\n"
    "        return;\n"
    "    }\n"
    // check for full transparency
    "    if (texColor == vec4(0, 0, 0, 0)) {\n"
    "        FragColor = vec4(0);\n"
    "        return;\n"
    "    }\n"
    // check for setSemiTrans(p, 1)
    "    bool isSemiTrans = vertexColor.a < 0.75;"
    // when a color has the 0x8000 bit left then it has the semitrans flag on
    "    bool colorSemiTrans = texColor.a > 0.0;"
    // PS1-accurate texture-color modulation: (tex5 * col8) >> 7
    "    vec3 tex5 = floor(texColor.rgb * 31.0 + 0.5);\n"
    "    vec3 col8 = min(floor(vertexColor.rgb * 127.5 + 0.5), vec3(255.0));\n"
    "    vec3 prod8 = min(tex5 * col8 / 16.0, vec3(255.0));\n"
    "    vec3 modColor = dither != 0u ? prod8 / 255.0\n"
    "                                 : floor(prod8 / 8.0) / 31.0;\n"
    "    FragColor = blend(applyDither(modColor), colorSemiTrans && "
    "isSemiTrans);\n"
    "}\n"};

typedef struct {
    GLint x, y, w, h;
} GLrecti;
typedef struct {
    GLint x, y;
} GLposi; // this is custom

static int glVer_required_major = 3;
static int glVer_required_minor = 3;
static bool use_gles = false;

static SDL_GLContext glContext = NULL;
static int glVer_major = 0;
static int glVer_minor = 0;
static GLuint shader_program = 0;
// shader_program with FLAT, for the untextured subtract tiles: the fade over a
// menu of 1536x720 took 5 ms in the whole shader (Switch 1)
static struct {
    GLuint program;
    GLint offset, half, target, flip;
} flat_shader;
static GLint uniform_resolution = 0;
static GLint uniform_tex_vram = 0;
static GLint uniform_draw_offset = 0;
static GLint uniform_half_pixel = 0;
static GLint uniform_sub_grid = 0;
static GLint uniform_target_size = 0;
static GLint uniform_hd_on = -1, uniform_hd_map = -1, uniform_hd_clamp = -1;
static GLint uniform_hd_bias = -1;

// The last values sent to the uniforms of shader_program that change between
// draws. Only this file writes this program, so an equal value is not sent
// again: after any glUniform the driver uploads the constants once more.
// NaN / -1: not known
static struct {
    int hd_on;
    float offset[2], half[2], grid[2], target[2], flip, map[4], clamp[4], bias;
} uni;

static void Uni1f(GLint loc, float* now, float x) {
    if (*now != x) {
        *now = x;
        glUniform1f(loc, x);
    }
}

static void Uni2f(GLint loc, float* now, float x, float y) {
    if (now[0] != x || now[1] != y) {
        now[0] = x;
        now[1] = y;
        glUniform2f(loc, x, y);
    }
}

static void Uni4fv(GLint loc, float* now, const float* v) {
    if (now[0] != v[0] || now[1] != v[1] || now[2] != v[2] || now[3] != v[3]) {
        memcpy(now, v, 4 * sizeof(*now));
        glUniform4fv(loc, 1, v);
    }
}

static void UniHdOn(int on) {
    if (uni.hd_on != on) {
        uni.hd_on = on;
        glUniform1i(uniform_hd_on, on);
    }
}
static GLint uniform_flip_y = -1;
static GLuint vram_texture;
static GLuint vram_fbo = 0;
// vram_texture again, for the point uploads. Mesa nvc0 flushes its texture
// cache only after an FBO change: points into the draw target (vram_fbo at
// internal_res 1) would let the next draw sample the old texels.
static GLuint vram_points_fbo = 0;
static GLuint scratch_texture = 0;
static GLuint scratch_fbo = 0;

int Psyz_FastVram = 1; // psyz/video.h
// 16x16 pixel cells of VRAM, one bit each: set where VRAM may differ from
// hd_shadow (the GPU wrote there)
static uint64_t gpu_cells[VRAM_H / 16];

// the bits of cells x0 to x1 - 1
static uint64_t CellBits(int x0, int x1) {
    return x1 > x0 ? (~0ULL >> (64 - (x1 - x0))) << x0 : 0;
}

static bool VramClip(SDL_Rect* r) {
    const SDL_Rect vram = {0, 0, VRAM_W, VRAM_H};
    return SDL_GetRectIntersection(r, &vram, r);
}

// marks every cell that r touches
static void Cells_Set(SDL_Rect r) {
    if (!VramClip(&r)) {
        return;
    }
    const uint64_t bits = CellBits(r.x / 16, (r.x + r.w + 15) / 16);
    for (int y = r.y / 16; y < (r.y + r.h + 15) / 16; y++) {
        gpu_cells[y] |= bits;
    }
}

static bool Cells_Any(SDL_Rect r) {
    if (!VramClip(&r)) {
        return false;
    }
    const uint64_t bits = CellBits(r.x / 16, (r.x + r.w + 15) / 16);
    for (int y = r.y / 16; y < (r.y + r.h + 15) / 16; y++) {
        if (gpu_cells[y] & bits) {
            return true;
        }
    }
    return false;
}

#define READBACK_BYTES (VRAM_W * VRAM_H * 4)
typedef struct {
    size_t offset;
    int w, h;
    u_long* dst;
    bool ram; // copied from hd_shadow at the call, not in the PBO
} Readback;
static GLuint readback_pbo = 0;
static GLsync readback_fence = 0;
static Readback readbacks[MAX_PENDING_STORES];
static int n_readbacks = 0;
static size_t readback_used = 0; // 4 bytes a pixel, the RAM ones too
static u16 ram_readbacks[READBACK_BYTES / 4];
static GLuint scaled_vram_texture = 0;
static GLuint scaled_vram_fbo = 0; // it's vram_fbo * internal_res
static unsigned internal_res = 1;
static unsigned set_internal_res = 1;
static GLposi display_area = {0, 0};
static GLposi display_size = {256, 240};
static GLposi cur_display_size = {-1, -1};
static GLposi draw_offset = {0, 0};
static GLposi draw_area_start = {0, 0};
static GLposi draw_area_end = {0x10000, 0x10000};
static SDL_Rect scissor_rect = {0, 0, VRAM_W, VRAM_H};

static void MarkRgb24Dirty(int x, int y, int w, int h) {
    if (display_rgb24 &&
        Rgb24RegionOverlaps(display_area.x, display_area.y, display_size.x,
                            display_size.y, x, y, w, h)) {
        rgb24_dirty = true;
    }
}

static bool CreateScaledVramFbo(int n);

static bool HasSeparateDrawTarget(void) { return scaled_vram_fbo != 0; }

static GLuint Init_CompileShaderDef(
    const char* define, const char* source, GLenum kind) {
    const char* sources[3] = {
        use_gles ? shader_prologue_es : shader_prologue_core, define, source};
    GLuint shader = glCreateShader(kind);
    glShaderSource(shader, 3, sources, NULL);
    glCompileShader(shader);

    int success;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (!success) {
        char compilerLog[512];
        glGetShaderInfoLog(shader, 512, NULL, compilerLog);
        switch (kind) {
        case GL_VERTEX_SHADER:
            ERRORF("vertex shader compilation failed:\n%s", compilerLog);
            break;
        case GL_FRAGMENT_SHADER:
            ERRORF("fragment shader compilation failed:\n%s", compilerLog);
            break;
        default:
            ERRORF("shader compilation failed:\n%s", compilerLog);
        }
    }
    return shader;
}

static GLuint Init_CompileShader(const char* source, GLenum kind) {
    return Init_CompileShaderDef("", source, kind);
}

static GLuint Init_SetupShader(const char* define) {
    GLuint vertShader =
        Init_CompileShader(vertex_shader_body, GL_VERTEX_SHADER);
    GLuint fragShader =
        Init_CompileShaderDef(define, fragment_shader_body, GL_FRAGMENT_SHADER);
    GLuint program = glCreateProgram();
    glAttachShader(program, vertShader);
    glAttachShader(program, fragShader);
    glLinkProgram(program);

    int success = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &success);
    if (!success) {
        char compilerLog[512];
        glGetShaderInfoLog(program, 512, NULL, compilerLog);
        ERRORF("shader linking failed:\n%s", compilerLog);
    }
    glDeleteShader(vertShader);
    glDeleteShader(fragShader);
    return program;
}

#include "screen_shaders.h"

#define FX_COUNT ((int)(sizeof(screen_shaders) / sizeof(screen_shaders[0])))
static struct {
    GLuint program, pre, warp; // 0 until the first use, or none
    GLint src_size, out_size; // of program
    GLint pre_src_size;
    bool plain, failed; // plain: one pass, the others cannot run
} fx[FX_COUNT];
typedef struct {
    GLuint tex, fbo;
    int w, h;
    GLenum format, filter;
} FxImage;
// fx_src: the game picture at 1x; fx_mid: the picture of the pre pass
static FxImage fx_src, fx_mid, fx_warp;
// the HD pictures over a bent shader, and the pass that bends them
static FxImage fx_over_img;
static struct {
    GLuint program;
    GLint origin, box;
    bool tried; // no retry every frame
} fx_bend;
static GLuint fx_vao;
#define FX_BEAMS 4
static struct {
    GLuint tex;
    float f; // of fx_beam_table
} fx_beam[FX_BEAMS];
static int fx_curve; // of the picture in fx_warp, -1: none yet
// texture units nothing else binds
enum { FX_UNIT_WARP = 5, FX_UNIT_BEAM };

// the RetroArch preset (PSYZ_SHADER_PRESET): what is asked for, and whether
// Glslp_Load has run for it (also a failed one: no retry every frame)
#include "glslp.h"
_Static_assert(PSYZ_SHADER_PRESET == FX_COUNT + 1, "the preset value");
static char preset_path[2][GLSLP_PATH], preset_params[1024];
static bool preset_held, preset_changed;

void Psyz_ShaderPreset(
    const char* first, const char* second, const char* params) {
    if (strcmp(preset_path[0], first) || strcmp(preset_path[1], second)) {
        snprintf(preset_path[0], sizeof(preset_path[0]), "%s", first);
        snprintf(preset_path[1], sizeof(preset_path[1]), "%s", second);
        preset_changed = true;
    }
    snprintf(preset_params, sizeof(preset_params), "%s", params);
}

int Psyz_ShaderParamCount(void) {
    return preset_held && !preset_changed ? Glslp_ParamCount() : 0;
}

PsyzShaderParam* Psyz_ShaderParam(int i) { return Glslp_Param(i); }

const char* Psyz_ShaderError(void) {
    return preset_held && !preset_changed ? Glslp_Error() : "";
}

// "ID=value;ID=value" over the loaded values; a hand edit may hold anything
static void Fx_PresetParams(void) {
    for (const char* p = preset_params; *p;) {
        const size_t n = strcspn(p, ";");
        const char* eq = memchr(p, '=', n);
        char* end = NULL;
        const float v = eq ? (float)SDL_strtod(eq + 1, &end) : 0;
        if (eq && end != eq + 1 && end == p + n && v == v) {
            for (int i = 0; i < Glslp_ParamCount(); i++) {
                PsyzShaderParam* q = Glslp_Param(i);
                if (strlen(q->id) == (size_t)(eq - p) &&
                    !memcmp(q->id, p, eq - p)) {
                    q->value = v < q->min ? q->min : v > q->max ? q->max : v;
                }
            }
        }
        p += n + (p[n] != 0);
    }
}

static void Fx_PresetFree(void) {
    if (preset_held) {
        Glslp_Free();
        preset_held = false;
    }
}

// at each present: load or free the preset as the settings are now
static void Fx_PresetSync(void) {
    if (Psyz_Shader != PSYZ_SHADER_PRESET || !preset_path[0][0]) {
        Fx_PresetFree();
        return;
    }
    if (preset_held && !preset_changed) {
        return;
    }
    preset_held = true;
    preset_changed = false;
    if (!Glslp_Load(preset_path[0], preset_path[1])) {
        ERRORF("shader preset %s %s: %s", preset_path[0], preset_path[1],
               Glslp_Error());
        return;
    }
    Fx_PresetParams();
}

static bool Fx_Active(void) {
    if (Psyz_Shader == PSYZ_SHADER_PRESET) {
        return glslp.npass && !glslp.broken;
    }
    return Psyz_Shader > 0 && Psyz_Shader <= FX_COUNT &&
           !fx[Psyz_Shader - 1].failed;
}

int Psyz_ShaderOn(void) { return Fx_Active(); }

// a built-in shader whose bend is known: not a preset, not a bent geom that
// runs in one pass
static bool Fx_Carries(void) {
    const int i = Psyz_Shader - 1;
    return i >= 0 && i < FX_COUNT && !fx[i].failed &&
           !(screen_shaders[i].warp && fx[i].plain && Psyz_ShaderCurve);
}

// 0 when it does not build
static GLuint Fx_Link(const char* vert, const char* frag, const char* name) {
    const GLuint vs = Init_CompileShader(vert, GL_VERTEX_SHADER);
    const GLuint fs = Init_CompileShader(frag, GL_FRAGMENT_SHADER);
    const GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glLinkProgram(program);
    GLint vs_ok = 0, fs_ok = 0, linked = 0;
    glGetShaderiv(vs, GL_COMPILE_STATUS, &vs_ok);
    glGetShaderiv(fs, GL_COMPILE_STATUS, &fs_ok);
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!vs_ok || !fs_ok || !linked) {
        char log[512] = "";
        glGetProgramInfoLog(program, sizeof(log), NULL, log);
        ERRORF("screen shader %s failed: %s", name, log);
        glDeleteProgram(program);
        return 0;
    }
    return program;
}

// a new texture, bound to the active unit
static GLuint Fx_Texture(GLint filter) {
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    return tex;
}

// leaves the program and the texture of unit 0 changed
static bool Fx_Build(int i) {
    const char* name = screen_shaders[i].name;
    const bool passes = screen_shaders[i].pre && !fx[i].plain;
    const GLuint program = Fx_Link(
        fx[i].plain ? screen_shaders[i].plain_vert : screen_shaders[i].vert,
        fx[i].plain ? screen_shaders[i].plain_frag : screen_shaders[i].frag,
        name);
    if (!program) {
        return false;
    }
    fx[i].program = program;
    fx[i].src_size = glGetUniformLocation(program, "u_src_size");
    fx[i].out_size = glGetUniformLocation(program, "u_out_size");
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "u_warp"), FX_UNIT_WARP);
    glUniform1i(glGetUniformLocation(program, "u_beam"), FX_UNIT_BEAM);
    if (passes) {
        fx[i].pre = Fx_Link(fx_vert, screen_shaders[i].pre, name);
        if (!fx[i].pre) {
            return false;
        }
        fx[i].pre_src_size = glGetUniformLocation(fx[i].pre, "u_src_size");
    }
    if (passes && screen_shaders[i].warp) {
        fx[i].warp = Fx_Link(fx_geom_vert, screen_shaders[i].warp, name);
        if (!fx[i].warp) {
            return false;
        }
    }
    return true;
}

// a w x h render target in *t; false when the driver cannot draw to the format.
// Leaves the texture of unit 0 and the draw framebuffer changed.
static bool Fx_Image(FxImage* t, GLenum format, int w, int h) {
    if (t->fbo && t->w == w && t->h == h && t->format == format) {
        return true;
    }
    if (!t->fbo) {
        t->tex = Fx_Texture(GL_NEAREST);
        t->filter = GL_NEAREST;
        glGenFramebuffers(1, &t->fbo);
    }
    glBindTexture(GL_TEXTURE_2D, t->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0,
                 format == GL_RG32F ? GL_RG : GL_RGBA,
                 format == GL_RGBA8 ? GL_UNSIGNED_BYTE : GL_FLOAT, NULL);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, t->fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, t->tex, 0);
    const bool ok = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) ==
                    GL_FRAMEBUFFER_COMPLETE;
    t->w = ok ? w : 0;
    t->h = ok ? h : 0;
    t->format = format;
    return ok;
}

// one triangle over a w x h target
static void Fx_Pass(GLuint fbo, int x, int y, int w, int h) {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glViewport(x, y, w, h);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

// the program and the targets of shader i; false when the driver cannot
static bool Fx_Ready(int i, int gw, int gh, SDL_Rect d) {
    if (!(fx[i].program || Fx_Build(i)) ||
        !Fx_Image(&fx_src, GL_RGBA8, gw, gh)) {
        return false;
    }
    if (!screen_shaders[i].pre || fx[i].plain) {
        return true;
    }
    const bool warp = screen_shaders[i].warp;
    if (!Fx_Image(&fx_mid, GL_RGBA16F, warp ? gw : d.w, gh)) {
        return false;
    }
    if (!warp) {
        return true;
    }
    if (fx_warp.w != d.w || fx_warp.h != d.h) {
        fx_curve = -1;
    }
    return Fx_Image(&fx_warp, GL_RG32F, d.w, d.h);
}

// Binds the beam table for f. The last ones are kept: a table takes 18 ms on
// Switch 1, and at 1080 lines the map has another scale than the play.
static void Fx_Beam(float f) {
    static int next;
    int i = 0;
    while (i < FX_BEAMS && !(fx_beam[i].tex && fx_beam[i].f == f)) {
        i++;
    }
    if (i < FX_BEAMS) {
        glBindTexture(GL_TEXTURE_2D, fx_beam[i].tex);
        return;
    }
    i = next;
    next = (next + 1) % FX_BEAMS;
    if (!fx_beam[i].tex) {
        fx_beam[i].tex = Fx_Texture(GL_LINEAR);
    }
    fx_beam[i].f = f;
    static float table[FX_BEAM_N * FX_BEAM_N];
    fx_beam_table(table, f);
    glBindTexture(GL_TEXTURE_2D, fx_beam[i].tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, FX_BEAM_N, FX_BEAM_N, 0, GL_RED,
                 GL_FLOAT, table);
}

// The present through the screen shader, in place of the blit to the window.
// s: texels of src_fbo, row s.y is the top of the picture; gw x gh: its size
// in game pixels; d: window coordinates, y from the bottom. Expects the
// scissor off; leaves src_fbo to read, the window to draw and the other state
// as it was (FX_UNIT_* keep their textures). False, with that framebuffer and
// texture state, when the shader is off or cannot run.
static bool Fx_Present(
    GLuint src_fbo, SDL_Rect s, int gw, int gh, SDL_Rect d) {
    if (!Fx_Active() || s.w <= 0 || s.h <= 0 || gw <= 0 || gh <= 0 ||
        d.w <= 0 || d.h <= 0) {
        return false;
    }
    if (Psyz_Shader == PSYZ_SHADER_PRESET) {
        return Glslp_Present(src_fbo, s, gw, gh, d);
    }
    const int i = Psyz_Shader - 1;
    GLint texture, program, vao, vp[4];
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    bool ok = Fx_Ready(i, gw, gh, d);
    if (!ok && screen_shaders[i].pre && !fx[i].plain) {
        ERRORF("screen shader %s: one pass only", screen_shaders[i].name);
        glDeleteProgram(fx[i].program);
        glDeleteProgram(fx[i].pre);
        glDeleteProgram(fx[i].warp);
        fx[i].program = fx[i].pre = fx[i].warp = 0;
        fx[i].plain = true;
        ok = Fx_Ready(i, gw, gh, d);
    }
    const bool passes = screen_shaders[i].pre && !fx[i].plain;
    const bool warp = passes && screen_shaders[i].warp;
    if (!ok) {
        ERRORF("screen shader %s cannot run", screen_shaders[i].name);
        fx[i].failed = true; // no retry every frame
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glUseProgram(program);
        glBindTexture(GL_TEXTURE_2D, texture);
        return false;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fx_src.fbo);
    glBlitFramebuffer(s.x, s.y, s.x + s.w, s.y + s.h, 0, 0, gw, gh,
                      GL_COLOR_BUFFER_BIT,
                      s.w == gw && s.h == gh ? GL_NEAREST : GL_LINEAR);
    glDisable(GL_BLEND);
    if (!fx_vao) {
        glGenVertexArrays(1, &fx_vao);
    }
    glBindVertexArray(fx_vao);
    if (warp) {
        if (fx_curve != Psyz_ShaderCurve) {
            fx_curve = Psyz_ShaderCurve;
            glUseProgram(fx[i].warp);
            glUniform2f(glGetUniformLocation(fx[i].warp, "u_out_size"),
                        (float)d.w, (float)d.h);
            glUniform1f(glGetUniformLocation(fx[i].warp, "u_curve"),
                        (float)fx_curve / 100.0f);
            Fx_Pass(fx_warp.fbo, 0, 0, d.w, d.h);
        }
        glActiveTexture(GL_TEXTURE0 + FX_UNIT_WARP);
        glBindTexture(GL_TEXTURE_2D, fx_warp.tex);
        glActiveTexture(GL_TEXTURE0 + FX_UNIT_BEAM);
        Fx_Beam((float)gh / (float)d.h);
    }
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, fx_src.tex);
    if (fx_src.filter != screen_shaders[i].filter) {
        fx_src.filter = screen_shaders[i].filter;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, fx_src.filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, fx_src.filter);
    }
    if (passes) {
        glUseProgram(fx[i].pre);
        glUniform2f(fx[i].pre_src_size, (float)gw, (float)gh);
        Fx_Pass(fx_mid.fbo, 0, 0, fx_mid.w, fx_mid.h);
        glBindTexture(GL_TEXTURE_2D, fx_mid.tex);
    }
    glUseProgram(fx[i].program);
    glUniform2f(fx[i].src_size, (float)gw, (float)gh);
    glUniform2f(fx[i].out_size, (float)d.w, (float)d.h);
    if (fx[i].plain) {
        glUniform1f(glGetUniformLocation(fx[i].program, "u_curve"),
                    (float)Psyz_ShaderCurve / 100.0f);
    }
    Fx_Pass(0, d.x, d.y, d.w, d.h);
    glEnable(GL_BLEND);
    glBindVertexArray(vao);
    glUseProgram(program);
    glBindTexture(GL_TEXTURE_2D, texture);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    return true;
}

static void Fx_Reset(void) {
    Fx_PresetFree();
    for (int i = 0; i < FX_COUNT; i++) {
        glDeleteProgram(fx[i].program); // 0 is ignored
        glDeleteProgram(fx[i].pre);
        glDeleteProgram(fx[i].warp);
    }
    memset(fx, 0, sizeof(fx));
    glDeleteProgram(fx_bend.program);
    memset(&fx_bend, 0, sizeof(fx_bend));
    FxImage* images[] = {&fx_src, &fx_mid, &fx_warp, &fx_over_img};
    for (int i = 0; i < 4; i++) {
        glDeleteFramebuffers(1, &images[i]->fbo);
        glDeleteTextures(1, &images[i]->tex);
        memset(images[i], 0, sizeof(*images[i]));
    }
    for (int i = 0; i < FX_BEAMS; i++) {
        glDeleteTextures(1, &fx_beam[i].tex);
        fx_beam[i].tex = 0;
    }
    glDeleteVertexArrays(1, &fx_vao);
    fx_vao = 0;
}

static PsyzOverlayInitCB_SDL3GL overlay_init_cb;
PsyzOverlayInitCB_SDL3GL Psyz_OverlayInit_SDL3GL(PsyzOverlayInitCB_SDL3GL cb) {
    const PsyzOverlayInitCB_SDL3GL prev = overlay_init_cb;
    overlay_init_cb = cb;
    return prev;
}

static void ResolveGlProfile(void) {
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(__SWITCH__)
    bool es = true;
#elif defined(_WIN32)
    bool es = false;
#elif defined(__APPLE__)
    bool es = false;
#else
    bool es = false;
    const char* env = SDL_getenv("PSYZ_VIDEO_GLES");
    if (env) {
        if (!SDL_strcasecmp(env, "1")) {
            es = true;
        }
    }
#endif
    use_gles = es;
    glVer_required_major = 3;
    glVer_required_minor = use_gles ? 0 : 3;
}

#ifndef __EMSCRIPTEN__
static void Fx_Warm(void);
#endif

bool InitPlatform(void) {
    if (is_platform_initialized) {
        return is_platform_init_successful;
    }
    // avoid re-initializing it continuously on failures
    is_platform_initialized = true;

#if defined(__EMSCRIPTEN__)
    // avoid yielding twice per frame
    SDL_SetHint(SDL_HINT_EMSCRIPTEN_ASYNCIFY, "0");
#endif

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        ERRORF("SDL_Init: %s", SDL_GetError());
        return false;
    }

    ResolveGlProfile();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, glVer_required_major);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, glVer_required_minor);
    if (use_gles) {
        SDL_GL_SetAttribute(
            SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    } else {
        SDL_GL_SetAttribute(
            SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    }
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 0);
    SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
    sdl3_window = SDL_CreateWindow(
        window_title, DEFAULT_FRONT_W, DEFAULT_FRONT_H,
        SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE |
            SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!sdl3_window) {
        ERRORF("SDL_CreateWindow: %s", SDL_GetError());
        return false;
    }

    glContext = SDL_GL_CreateContext(sdl3_window);
    if (!glContext) {
        ERRORF("opengl init failed: %s", SDL_GetError());
        return false;
    }
    SDL_GL_MakeCurrent(sdl3_window, glContext);

#if defined(_WIN32) || defined(__APPLE__)
    if (!gladLoadGL()) {
        ERRORF("gladLoadGL failed");
        return false;
    }
#endif

    const char* glStrVersion = (const char*)glGetString(GL_VERSION);
    const char* glStrVersionNum = glStrVersion;
    while (*glStrVersionNum &&
           (*glStrVersionNum < '0' || *glStrVersionNum > '9')) {
        glStrVersionNum++;
    }
#ifdef _MSC_VER
    sscanf_s(glStrVersionNum, "%d.%d", &glVer_major, &glVer_minor);
#else
    sscanf(glStrVersionNum, "%d.%d", &glVer_major, &glVer_minor);
#endif
    const char* profile_name = use_gles ? "opengl es" : "opengl";
    if (glVer_major < glVer_required_major ||
        (glVer_major == glVer_required_major &&
         glVer_minor < glVer_required_minor)) {
        ERRORF("%s %d.%d not supported (%d.%d or above is required)",
               profile_name, glVer_major, glVer_minor, glVer_required_major,
               glVer_required_minor);
        return false;
    }

    INFOF("%s %d.%d initialized", profile_name, glVer_major, glVer_minor);
    INFOF("renderer: %s", (const char*)glGetString(GL_RENDERER));
    const GLuint flat = Init_SetupShader("#define FLAT\n");
    flat_shader.program = flat;
    flat_shader.offset = glGetUniformLocation(flat, "drawOffset");
    flat_shader.half = glGetUniformLocation(flat, "halfPixel");
    flat_shader.target = glGetUniformLocation(flat, "targetSize");
    flat_shader.flip = glGetUniformLocation(flat, "flipY");
    shader_program = Init_SetupShader("");
    if (!shader_program) {
        ERRORF("failed to compile shaders: %s", SDL_GetError());
        return false;
    }
    glUseProgram(shader_program);
    memset(&uni, 0xFF, sizeof(uni)); // a new program: nothing is known
    uniform_resolution = glGetUniformLocation(shader_program, "resolution");
    uniform_tex_vram = glGetUniformLocation(shader_program, "texVram");
    uniform_draw_offset = glGetUniformLocation(shader_program, "drawOffset");
    uniform_half_pixel = glGetUniformLocation(shader_program, "halfPixel");
    uniform_sub_grid = glGetUniformLocation(shader_program, "subGrid");
    glUniform2f(uniform_sub_grid, 1.0f, 1.0f);
    uniform_target_size = glGetUniformLocation(shader_program, "targetSize");
    uniform_hd_on = glGetUniformLocation(shader_program, "hdOn");
    uniform_hd_map = glGetUniformLocation(shader_program, "hdMap");
    uniform_hd_clamp = glGetUniformLocation(shader_program, "hdClamp");
    uniform_hd_bias = glGetUniformLocation(shader_program, "hdBias");
    glUniform1i(glGetUniformLocation(shader_program, "texHd"), 1);
    glUniform1i(uniform_hd_on, 0);
    uniform_flip_y = glGetUniformLocation(shader_program, "flipY");
    glUniform1f(uniform_flip_y, 1.0f);
    {
        GLint max_size = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
        INFOF("GL_MAX_TEXTURE_SIZE %d", max_size);
    }

    glUniform1i(uniform_tex_vram, 0);
    glUniform2f(uniform_draw_offset, 0, 0);
    glUniform2f(uniform_target_size, (float)VRAM_W, (float)VRAM_H);
    glGenTextures(1, &vram_texture);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, vram_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_BLEND);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, VRAM_W, VRAM_H, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    memset(gpu_cells, 0xFF, sizeof(gpu_cells)); // unknown

    glGenFramebuffers(1, &vram_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, vram_fbo);
    glFramebufferTexture2D(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, vram_texture, 0);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        ERRORF("VRAM FBO creation failed");
        return false;
    }
    glGenFramebuffers(1, &vram_points_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, vram_points_fbo);
    glFramebufferTexture2D(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, vram_texture, 0);

#if defined(__EMSCRIPTEN__)
    // webgl won't let us read a texture we are drawing to. keep a separate
    // target
    if (!CreateScaledVramFbo(1)) {
        return false;
    }
#endif

    glBindFramebuffer(
        GL_FRAMEBUFFER, HasSeparateDrawTarget() ? scaled_vram_fbo : vram_fbo);
    glViewport(0, 0, VRAM_W, VRAM_H);

    cur_tpage = 0;
    Sdl3Common_TimingInit();
#ifndef __EMSCRIPTEN__
    Fx_Warm(); // after the timing: it prints its time
#endif

    is_platform_init_successful = true;
    Sdl3Common_VideoInit();
    if (overlay_init_cb) {
        overlay_init_cb(sdl3_window, glContext);
    }
    return true;
}

static bool PlatformBackend_SetDriverVsync(bool enable) {
    return SDL_GL_SetSwapInterval(enable ? 1 : 0) && enable;
}

static void UpdateScissor(void);

static GLuint GetDrawFbo(void) {
    return HasSeparateDrawTarget() ? scaled_vram_fbo : vram_fbo;
}

static void BindDrawFbo(void) {
    glBindFramebuffer(GL_FRAMEBUFFER, GetDrawFbo());
    glViewport(0, 0, VRAM_W * internal_res, VRAM_H * internal_res);
}

// mirror a native VRAM region into the scaled draw target
static void SyncNativeVramToScaled(int x, int y, int w, int h) {
    if (!HasSeparateDrawTarget() || w <= 0 || h <= 0) {
        return;
    }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, vram_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scaled_vram_fbo);
    glBlitFramebuffer(x, y, x + w, y + h, x * internal_res, y * internal_res,
                      (x + w) * internal_res, (y + h) * internal_res,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, scaled_vram_fbo);
    glEnable(GL_SCISSOR_TEST);
}

static void SyncScaledVramToNative(void) {
    if (!HasSeparateDrawTarget()) {
        return;
    }
    int x0 = CLAMP(draw_area_start.x, 0, VRAM_W);
    int y0 = CLAMP(draw_area_start.y, 0, VRAM_H);
    int x1 = CLAMP(draw_area_end.x + 1, 0, VRAM_W);
    int y1 = CLAMP(draw_area_end.y + 1, 0, VRAM_H);
    if (x1 <= x0 || y1 <= y0) {
        return;
    }
    Cells_Set((SDL_Rect){x0, y0, x1 - x0, y1 - y0});
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, scaled_vram_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, vram_fbo);
    glBlitFramebuffer(
        x0 * internal_res, y0 * internal_res, x1 * internal_res,
        y1 * internal_res, x0, y0, x1, y1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    MarkRgb24Dirty(x0, y0, x1 - x0, y1 - y0);
    glBindFramebuffer(GL_FRAMEBUFFER, scaled_vram_fbo);
    glEnable(GL_SCISSOR_TEST);
}

static bool CreateScaledVramFbo(int n) {
    if (readback_fence) {
        glDeleteSync(readback_fence);
        readback_fence = 0;
    }
    if (readback_pbo) {
        glDeleteBuffers(1, &readback_pbo);
        readback_pbo = 0;
    }
    n_readbacks = 0;
    readback_used = 0;
    if (scaled_vram_texture) {
        glDeleteTextures(1, &scaled_vram_texture);
        scaled_vram_texture = 0;
    }
    if (scaled_vram_fbo) {
        glDeleteFramebuffers(1, &scaled_vram_fbo);
        scaled_vram_fbo = 0;
    }
    glGenTextures(1, &scaled_vram_texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scaled_vram_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, VRAM_W * n, VRAM_H * n, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &scaled_vram_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, scaled_vram_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           scaled_vram_texture, 0);
    bool ok =
        glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindTexture(GL_TEXTURE_2D, vram_texture);
    if (!ok) {
        ERRORF("scaled VRAM FBO creation failed (%dx)", n);
        glDeleteTextures(1, &scaled_vram_texture);
        scaled_vram_texture = 0;
        glDeleteFramebuffers(1, &scaled_vram_fbo);
        scaled_vram_fbo = 0;
    }
    return ok;
}

// ensure scaled VRAM does not exceed max allowed texture size
static unsigned AdjustInternalRes(unsigned scale) {
    unsigned n = scale;
    GLint vram_size = VRAM_W > VRAM_H ? VRAM_W : VRAM_H;
    GLint max_tex_size = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex_size);
    while (n > 1 && (GLint)(vram_size * n) > max_tex_size) {
        n--;
    }
    if (n != scale) {
        WARNF("internal resolution %dx exceeds GL_MAX_TEXTURE_SIZE=%d, "
              "fallback to internal resolution %dx",
              scale, max_tex_size, n);
    }
    return n;
}

static void ApplyPendingInternalRes(void) {
    if (!sdl3_window || !is_platform_init_successful) {
        return;
    }
    // HD primitives in the last frames: output resolution, or the PNG
    // pixels are lost on a 1x canvas
    // not with a screen shader: it draws the picture at 1x, HD art is drawn
    // into it through its mipmaps
    const bool hd_forced = hd_recent > 0 && !hd_res_failed && !Fx_Active();
    unsigned want = set_internal_res;
    if (internal_res_auto || hd_forced) {
        VideoLayout layout = ResolveVideoLayout();
        unsigned a = GetAutoInternalRes(&layout);
        if (internal_res_auto) {
            set_internal_res = a;
        }
        want = MAX(a, set_internal_res);
    }
    if (want == internal_res) {
        return;
    }
    unsigned n = AdjustInternalRes(want);
    if (n == internal_res) {
        return;
    }
    Draw_FlushBuffer(); // render pending prims with the old multiplier
    bool need_separate_target = n > 1;
#if defined(__EMSCRIPTEN__)
    need_separate_target = true;
#endif
    if (need_separate_target && !CreateScaledVramFbo(n)) {
        n = 1;
        if (hd_forced) {
            hd_res_failed = true; // HD stays at 1x, no retry every frame
        } else {
            set_internal_res = 1;
            internal_res_auto = false;
        }
    }
    if (need_separate_target && HasSeparateDrawTarget()) {
        // scale native VRAM to scaled VRAM according to internal resolution
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, vram_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scaled_vram_fbo);
        glBlitFramebuffer(0, 0, VRAM_W, VRAM_H, 0, 0, VRAM_W * n, VRAM_H * n,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glEnable(GL_SCISSOR_TEST);
    } else if (HasSeparateDrawTarget() || scaled_vram_texture) {
        glDeleteTextures(1, &scaled_vram_texture);
        scaled_vram_texture = 0;
        glDeleteFramebuffers(1, &scaled_vram_fbo);
        scaled_vram_fbo = 0;
    }
    internal_res = n;
    hd_st.res_changes++;
    BindDrawFbo();
    UpdateScissor();
    INFOF("internal resolution set to %dx (%dx%d)", n, VRAM_W * n, VRAM_H * n);
}

static bool EnsureScratchFbo(void);

static SDL_Rect ScaleRect(SDL_Rect r, int n) {
    return (SDL_Rect){r.x * n, r.y * n, r.w * n, r.h * n};
}

static void RestoreDrawTarget(void) {
    const SDL_Rect s = ScaleRect(scissor_rect, (int)internal_res);
    BindDrawFbo();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, vram_texture);
    glEnable(GL_SCISSOR_TEST);
    glScissor(s.x, s.y, s.w, s.h);
}

static void Blit(GLuint src, SDL_Rect s, GLuint dst, SDL_Rect d) {
    if (s.w <= 0 || s.h <= 0 || d.w <= 0 || d.h <= 0) {
        return;
    }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst);
    glBlitFramebuffer(s.x, s.y, s.x + s.w, s.y + s.h, d.x, d.y, d.x + d.w,
                      d.y + d.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    RestoreDrawTarget();
}

static void FillRect(GLuint fbo, SDL_Rect area, u8 r, u8 g, u8 b) {
    if (area.w <= 0 || area.h <= 0) {
        return;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glEnable(GL_SCISSOR_TEST);
    glScissor(area.x, area.y, area.w, area.h);
    glClearColor((float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    RestoreDrawTarget();
}

// Small uploads as GL_POINTS. On the Switch each glTexSubImage2D creates and
// frees a GPU buffer object (~0.35 ms of CPU, any size); glBufferSubData and a
// draw do not. Desktop core keeps the default point size, 1.
#define PU_MAX_PIXELS 16384
#define PU_BYTES (1 << 20) // the ring: one orphan per 16 full-size uploads
static struct {
    GLuint program, vao, vbo;
    GLint size;
    int used; // bytes of the ring
    bool failed, saved;
    GLint prev_program, prev_vao, prev_vbo;
    GLboolean blend, dither, discard, mask[4];
} pu;
static char pu_result[40] = "not run";

const char* Psyz_PointUploadsCheck(void) { return pu_result; }

static const char pu_vert[] =
    "layout(location = 0) in vec4 color;\n"
    "uniform vec2 size;\n" // the rect, which is the viewport
    "flat out highp vec4 c;\n"
    "void main() {\n"
    "    int w = int(size.x);\n"
    "    vec2 p = vec2(gl_VertexID % w, gl_VertexID / w) + 0.5;\n"
    "    gl_Position = vec4(p / size * 2.0 - 1.0, 0.0, 1.0);\n"
    "    gl_PointSize = 1.0;\n"
    "    c = color;\n"
    "}\n";
// self-check: the same points, colored by a texture
static const char pu_sample_vert[] =
    "uniform highp sampler2D tex;\n"
    "uniform vec2 size;\n"
    "flat out highp vec4 c;\n"
    "void main() {\n"
    "    int w = int(size.x);\n"
    "    ivec2 t = ivec2(gl_VertexID % w, gl_VertexID / w);\n"
    "    gl_Position = vec4((vec2(t) + 0.5) / size * 2.0 - 1.0, 0.0, 1.0);\n"
    "    gl_PointSize = 1.0;\n"
    "    c = texelFetch(tex, t, 0);\n"
    "}\n";
static const char pu_frag[] = "flat in highp vec4 c;\n"
                              "out vec4 o;\n"
                              "void main() { o = c; }\n";

// w x h tight RGBA8 pixels to (x, y) of fbo; pu.program, vao and vbo bound
static void Pu_Draw(GLuint fbo, int x, int y, int w, int h, const u8* src) {
    const int bytes = w * h * 4;
    if (pu.used + bytes > PU_BYTES) { // orphan: a pending draw reads the old
        glBufferData(GL_ARRAY_BUFFER, PU_BYTES, NULL, GL_STREAM_DRAW);
        pu.used = 0;
    }
    glBufferSubData(GL_ARRAY_BUFFER, pu.used, bytes, src);
    glVertexAttribPointer(
        0, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, (const void*)(uintptr_t)pu.used);
    pu.used += bytes;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glDisable(GL_SCISSOR_TEST); // a Blit in between turns it on again
    glViewport(x, y, w, h);
    glUniform2f(pu.size, (float)w, (float)h);
    glDrawArrays(GL_POINTS, 0, w * h);
}

// The sequence of the game: points through the FBO P of a texture, then a draw
// into its FBO D that samples them. Twice, so the second patch meets a texture
// that was sampled before. The draws go to spare rows, one group per round.
static void Pu_Check(GLuint sample, Uint64 t0) {
    enum { W = 64, H = 4, N = W * H * 4, PX = 5, PY = 1, PW = 30, PH = 2 };
    u8 pat[N], patch[PW * PH * 4], want[2 * N], got[2 * N];
    for (int i = 0; i < W * H; i++) { // each channel takes all 256 values
        pat[i * 4 + 0] = (u8)i;
        pat[i * 4 + 1] = (u8)(255 - i);
        pat[i * 4 + 2] = (u8)(i + 128);
        pat[i * 4 + 3] = (u8)(i ^ 0x55);
    }
    GLuint tex, fbo[2]; // P, D
    glGenTextures(1, &tex);
    glGenFramebuffers(2, fbo);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H * 3, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    for (int i = 0; i < 2; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[i]);
        glFramebufferTexture2D(
            GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    }
    glUseProgram(sample); // its sampler is unit 0
    glUniform2f(glGetUniformLocation(sample, "size"), W, H);
    glUseProgram(pu.program);
    Pu_Draw(fbo[0], 0, 0, W, H, pat);
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < PW * PH; i++) {
            u8* to = &pat[((PY + i / PW) * W + PX + i % PW) * 4];
            for (int c = 0; c < 4; c++) {
                patch[i * 4 + c] = to[c] = (u8)(to[c] ^ (0xFF >> round));
            }
        }
        Pu_Draw(fbo[0], PX, PY, PW, PH, patch);
        memcpy(want + round * N, pat, N);
        glUseProgram(sample);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[1]);
        glViewport(0, H * (round + 1), W, H);
        glDrawArrays(GL_POINTS, 0, W * H);
        glUseProgram(pu.program);
    }
    GLint pack;
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    memset(got, 0, sizeof(got));
    glReadPixels(0, H, W, H * 2, GL_RGBA, GL_UNSIGNED_BYTE, got);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pack);
    glDeleteFramebuffers(2, fbo);
    glDeleteTextures(1, &tex);
    int wrong = 0;
    for (int i = 0; i < W * H * 2; i++) {
        wrong += memcmp(&got[i * 4], &want[i * 4], 4) != 0;
    }
    if (wrong) {
        pu.failed = true;
        snprintf(pu_result, sizeof(pu_result), "%d of %d pixels wrong", wrong,
                 W * H * 2);
    } else {
        snprintf(pu_result, sizeof(pu_result), "ok");
    }
    INFOF("point uploads: %s, %.1f ms", pu_result,
          GetElapsedMicroseconds(t0, SDL_GetPerformanceCounter()) / 1000.0);
}

// false: use glTexSubImage2D. The first call of a load saves the state that
// Pu_End puts back; the first call of all builds and checks.
static bool Pu_Begin(void) {
    if (pu.failed) {
        return false;
    }
    if (pu.saved) {
        return true;
    }
    pu.saved = true;
    glGetIntegerv(GL_CURRENT_PROGRAM, &pu.prev_program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &pu.prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &pu.prev_vbo);
    pu.blend = glIsEnabled(GL_BLEND);
    pu.dither = glIsEnabled(GL_DITHER);
    pu.discard = glIsEnabled(GL_RASTERIZER_DISCARD);
    glGetBooleanv(GL_COLOR_WRITEMASK, pu.mask);
    glDisable(GL_BLEND);
    glDisable(GL_DITHER);
    glDisable(GL_RASTERIZER_DISCARD);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    const bool build = !pu.program;
    const Uint64 t0 = SDL_GetPerformanceCounter(); // the self-check's cost
    GLuint sample = 0;
    if (build) {
        pu.program = Fx_Link(pu_vert, pu_frag, "point upload");
        sample = Fx_Link(pu_sample_vert, pu_frag, "point upload check");
        if (!pu.program || !sample) {
            glDeleteProgram(sample);
            pu.failed = true;
            snprintf(pu_result, sizeof(pu_result), "no shader");
            return false;
        }
        pu.size = glGetUniformLocation(pu.program, "size");
        glGenVertexArrays(1, &pu.vao);
        glGenBuffers(1, &pu.vbo);
    }
    glUseProgram(pu.program);
    glBindVertexArray(pu.vao);
    glBindBuffer(GL_ARRAY_BUFFER, pu.vbo);
    if (build) {
        glEnableVertexAttribArray(0);
        glBufferData(GL_ARRAY_BUFFER, PU_BYTES, NULL, GL_STREAM_DRAW);
        Pu_Check(sample, t0);
        glDeleteProgram(sample);
    }
    return !pu.failed;
}

// the end of a load: the state of before, and the draw target as after a Blit
static void Pu_End(void) {
    if (!pu.saved) {
        return;
    }
    pu.saved = false;
    glUseProgram((GLuint)pu.prev_program);
    glBindVertexArray((GLuint)pu.prev_vao);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)pu.prev_vbo);
    if (pu.blend) {
        glEnable(GL_BLEND);
    }
    if (pu.dither) {
        glEnable(GL_DITHER);
    }
    if (pu.discard) {
        glEnable(GL_RASTERIZER_DISCARD);
    }
    glColorMask(pu.mask[0], pu.mask[1], pu.mask[2], pu.mask[3]);
    RestoreDrawTarget(); // also binds vram_texture again
}

static void UploadImage(GLuint tex, GLuint fbo, int x, int y, const u8* buf,
                        int pitch, int sx, int sy, int w, int h) {
    if (Psyz_FastVram && fbo && sx == 0 && w == pitch &&
        w * h <= PU_MAX_PIXELS && Pu_Begin()) {
        Pu_Draw(fbo, x, y, w, h, buf + (size_t)sy * pitch * 4);
        pt.load_points++;
        return;
    }
    pt.load_direct++;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, sx);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, sy);
    glTexSubImage2D(
        GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glBindTexture(GL_TEXTURE_2D, vram_texture);
}

static GLuint canvas_tex[FB_COUNT];
static GLuint canvas_fbo[FB_COUNT];
static unsigned canvas_res;  // internal resolution of canvas_tex, 0 for none
static PsyzSize canvas_size; // native resolution of canvas_tex, in game pixels
static GLuint keep_tex, keep_fbo; // Psyz_VideoKeepCanvas, hd_keep its rect
static int keep_w, keep_h;
static bool keep_batch; // the open batch samples the kept canvas

static void CopyVramToCanvas(int fb_index, SDL_Rect vram) {
    const FbOrigin s = canvas_shift[fb_index];
    const SDL_Rect fb = GetFbRect(fb_index);
    const SDL_Rect tex = {-s.x, -s.y, canvas_size.w, canvas_size.h};
    if (!SDL_GetRectIntersection(&vram, &fb, &vram) ||
        !SDL_GetRectIntersection(&vram, &tex, &vram)) {
        return;
    }
    const SDL_Rect dst = {vram.x + s.x, vram.y + s.y, vram.w, vram.h};
    Blit(GetDrawFbo(), ScaleRect(vram, (int)internal_res), canvas_fbo[fb_index],
         ScaleRect(dst, (int)canvas_res));
}

static void SyncCanvasToVram(int fb_index) {
    const SDL_Rect r = canvas_dirty[fb_index];
    const FbOrigin s = canvas_shift[fb_index];
    if (r.w <= 0 || r.h <= 0 || !canvas_fbo[fb_index]) {
        return;
    }
    const SDL_Rect c =
        ScaleRect((SDL_Rect){r.x + s.x, r.y + s.y, r.w, r.h}, (int)canvas_res);
    Cells_Set(r);
    Blit(canvas_fbo[fb_index], c, vram_fbo, r);
    if (HasSeparateDrawTarget()) {
        Blit(canvas_fbo[fb_index], c, scaled_vram_fbo,
             ScaleRect(r, (int)internal_res));
    }
    MarkRgb24Dirty(r.x, r.y, r.w, r.h);
    canvas_dirty[fb_index] = (SDL_Rect){0, 0, 0, 0};
}

static void SyncDirtyCanvases(const SDL_Rect* region) {
    for (int i = 0; i < fb_origin_count; i++) {
        if (!region || SDL_HasRectIntersection(region, &canvas_dirty[i])) {
            SyncCanvasToVram(i);
        }
    }
}

// VRAM holds hd_shadow's pixels in r again: only the cells wholly inside
static void Cells_Clean(SDL_Rect r) {
    if (!VramClip(&r)) {
        return;
    }
    const uint64_t bits = CellBits((r.x + 15) / 16, (r.x + r.w) / 16);
    for (int y = (r.y + 15) / 16; y < (r.y + r.h) / 16; y++) {
        gpu_cells[y] &= ~bits;
    }
    // the canvases own the framebuffers
    for (int i = 0; i < fb_origin_count; i++) {
        const SDL_Rect fb = GetFbRect(i);
        if (SDL_HasRectIntersection(&r, &fb)) {
            Cells_Set(fb);
        }
    }
}

// VRAM holds what hd_shadow holds in all of r, and no canvas has newer pixels
static bool Cells_Match(SDL_Rect r) {
    if (r.x < 0 || r.y < 0 || r.w <= 0 || r.h <= 0 || r.x + r.w > VRAM_W ||
        r.y + r.h > VRAM_H) {
        return false;
    }
    for (int i = 0; i < fb_origin_count; i++) {
        const SDL_Rect fb = GetFbRect(i);
        if (SDL_HasRectIntersection(&r, &fb) ||
            SDL_HasRectIntersection(&r, &canvas_dirty[i])) {
            return false;
        }
    }
    return !Cells_Any(r);
}

// VRAM becomes the only copy of the framebuffers outside of native mode
static void LeaveNative(void) {
    for (int i = 0; i < fb_origin_count; i++) {
        SyncCanvasToVram(i);
        DiscardCanvas(i);
    }
}

static void ReleaseCanvases(void) {
    for (int i = 0; i < FB_COUNT; i++) {
        if (canvas_fbo[i]) {
            glDeleteFramebuffers(1, &canvas_fbo[i]);
            canvas_fbo[i] = 0;
        }
        if (canvas_tex[i]) {
            glDeleteTextures(1, &canvas_tex[i]);
            canvas_tex[i] = 0;
        }
        DiscardCanvas(i);
    }
    canvas_res = 0;
    canvas_size = (PsyzSize){0, 0};
}

static bool EnsureCanvases(const VideoLayout* l) {
    const bool same_size = canvas_fbo[0] && canvas_size.w == l->canvas.w &&
                           canvas_size.h == l->canvas.h;
    if (same_size && canvas_res == internal_res) {
        return true;
    }
    SyncDirtyCanvases(NULL);
    if (!same_size) {
        ReleaseCanvases();
    }
    const SDL_Rect area = {0, 0, l->canvas.w, l->canvas.h};
    const SDL_Rect old_area = ScaleRect(area, (int)canvas_res);
    const SDL_Rect new_area = ScaleRect(area, (int)internal_res);
    bool ok = true;
    for (int i = 0; ok && i < FB_COUNT; i++) {
        GLuint tex = 0, fbo = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, new_area.w, new_area.h, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex, 0);
        ok = tex && fbo &&
             glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        if (same_size) {
            // The other page can still be presented before it is drawn again.
            // VRAM holds its center only, so copy the whole old canvas.
            if (ok && i < fb_origin_count && IsCanvasLayoutCurrent(l, i)) {
                Blit(canvas_fbo[i], old_area, fbo, new_area);
            } else {
                DiscardCanvas(i);
            }
            glDeleteFramebuffers(1, &canvas_fbo[i]);
            glDeleteTextures(1, &canvas_tex[i]);
        }
        canvas_tex[i] = tex;
        canvas_fbo[i] = fbo;
    }
    RestoreDrawTarget();
    if (!ok) {
        ERRORF("canvas FBO creation failed (%dx)", internal_res);
        ReleaseCanvases();
        return false;
    }
    canvas_res = internal_res;
    canvas_size = l->canvas;
    return true;
}

static bool PrepareCanvas(const VideoLayout* l, int fb_index) {
    if (!EnsureCanvases(l)) {
        return false;
    }
    if (!IsCanvasLayoutCurrent(l, fb_index)) {
        SyncCanvasToVram(fb_index);
        FillRect(canvas_fbo[fb_index],
                 ScaleRect((SDL_Rect){0, 0, canvas_size.w, canvas_size.h},
                           (int)canvas_res),
                 0, 0, 0);
        canvas_dirty[fb_index] = (SDL_Rect){0, 0, 0, 0};
        canvas_shift[fb_index] = GetCanvasShift(l, fb_index);
        CopyVramToCanvas(fb_index, GetFbRect(fb_index));
    }
    return true;
}

// places the RGBA8888 image on the canvas, past the VRAM edges
static void CanvasUploadImage(
    const VideoLayout* l, int fb_index, const PS1_RECT* rect, const u8* buf) {
    const FbOrigin s = canvas_shift[fb_index];
    const SDL_Rect img = {rect->x + s.x, rect->y + s.y, rect->w, rect->h};
    const SDL_Rect canvas = {0, 0, l->canvas.w, l->canvas.h};
    SDL_Rect dst;
    if (!SDL_GetRectIntersection(&img, &canvas, &dst)) {
        return;
    }
    if (canvas_res == 1) {
        UploadImage(canvas_tex[fb_index], canvas_fbo[fb_index], dst.x, dst.y,
                    buf, rect->w, dst.x - img.x, dst.y - img.y, dst.w, dst.h);
        return;
    }
    // uploads can't scale: stage in the scratch texture and blit it
    if (!EnsureScratchFbo()) {
        return;
    }
    UploadImage(scratch_texture, scratch_fbo, 0, 0, buf, rect->w,
                dst.x - img.x, dst.y - img.y, dst.w, dst.h);
    Blit(scratch_fbo, (SDL_Rect){0, 0, dst.w, dst.h}, canvas_fbo[fb_index],
         ScaleRect(dst, (int)canvas_res));
}

// the area the open batch draws on; a prim sampling it must see that batch
static SDL_Rect PendingBatchRect(void) {
    if (n_vertices == 0) {
        return (SDL_Rect){0, 0, 0, 0};
    }
    return scissor_rect;
}

// Psyz_VideoSetDarken: the vertex alpha below 0.25 tells the shader
static bool darken;
#define DARKEN_ALPHA 0x20
int Psyz_VideoSetDarken(int on) {
    darken = on != 0;
    return 1;
}

// A melt that copies a wide framebuffer to VRAM gets only its 256x240
// middle. The copy of the whole canvas stands for that VRAM rect: a 16-bit
// primitive inside the rect samples it, stretched from the framebuffer to
// the canvas, until a write into the rect.
int Psyz_VideoKeepCanvas(int fb_x, int fb_y, int x, int y, int w, int h) {
    hd_keep.on = false;
    if (!sdl3_window) {
        return 0;
    }
    Draw_FlushBuffer();
    const VideoLayout l = ResolveVideoLayout();
    const int fb = l.native ? FindFbByOrigin(fb_x, fb_y) : -1;
    if (fb < 0 || !canvas_fbo[fb] || !IsCanvasLayoutCurrent(&l, fb) ||
        (canvas_size.w <= fb_size.w && canvas_size.h <= fb_size.h)) {
        return 0;
    }
    const int tw = canvas_size.w * (int)canvas_res;
    const int th = canvas_size.h * (int)canvas_res;
    if (keep_w != tw || keep_h != th) {
        if (!keep_tex) {
            glGenTextures(1, &keep_tex);
            glGenFramebuffers(1, &keep_fbo);
        }
        glBindTexture(GL_TEXTURE_2D, keep_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
        glBindFramebuffer(GL_FRAMEBUFFER, keep_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, keep_tex, 0);
        const bool ok =
            glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        RestoreDrawTarget();
        keep_w = ok ? tw : 0;
        keep_h = ok ? th : 0;
        if (!ok) {
            return 0;
        }
    }
    Hd_OverKeep(fb);
    Blit(canvas_fbo[fb], (SDL_Rect){0, 0, tw, th}, keep_fbo,
         (SDL_Rect){0, 0, tw, th});
    hd_keep.x = x;
    hd_keep.y = y;
    hd_keep.w = w;
    hd_keep.h = h;
    hd_keep.on = true;
    INFOF("canvas %dx%d kept for %d,%d %dx%d", canvas_size.w, canvas_size.h,
          x, y, w, h);
    return 1;
}

// makes VRAM up to date for readers outside of the draw path
static void SyncCanvasesForRead(void) {
    if (res_request.w != 0) {
        Draw_FlushBuffer();
        SyncDirtyCanvases(NULL);
    } else {
        LeaveNative();
    }
}

static bool PrepareRgb24(void) {
    if (rgb24_texture && !rgb24_dirty)
        return true;
    u8* rgb = AllocRgb24Region(
        display_area.x, display_area.y, display_size.x, display_size.y);
    if (!rgb)
        return false;
    if (!rgb24_texture) {
        glGenTextures(1, &rgb24_texture);
        glGenFramebuffers(1, &rgb24_fbo);
    }
    glBindTexture(GL_TEXTURE_2D, rgb24_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, display_size.x, display_size.y, 0,
                 GL_RGB, GL_UNSIGNED_BYTE, rgb);
    free(rgb);
    glBindFramebuffer(GL_FRAMEBUFFER, rgb24_fbo);
    glFramebufferTexture2D(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rgb24_texture, 0);
    rgb24_dirty = false;
    return true;
}

// the underlay hides the whole window in this present (Psyz_UnderlayCoversCB)
static bool under_covered;

static void Hd_OverAfterFx(int fb, SDL_Rect d);
static void Hd_DrawOver(int fb, GLuint fbo, SDL_Rect d);
static void Late_Draw(int fb, SDL_Rect vp, SDL_Rect src, bool screen);
static void Late_DrawScreen(int win_w, int win_h);

// Psyz_VideoSkipPresent: count the hd_over entries as shown, as a present
// would. Unshown entries are never dropped: over a long replay they filled
// hd_over, the later HD primitives went to the canvas resolution, and the
// first real present drew the stale ones.
static void PlatformBackend_SkipPresent(void) {
    for (int i = 0; i < hd_over_count; i++) {
        hd_over[i].shown = true;
        hd_live.stale = true;
    }
}

// Test aid for the PC: PSYZ_FRAME_HASH=<file> writes one line per shown frame,
// "<frame> <w>x<h> <FNV-1a of the window pixels>", to compare two builds over
// one replay. PSYZ_FRAME_DUMP=<step>,<dir> also writes each step-th frame as
// <dir>/<frame>.ppm.
#if !defined(__SWITCH__) && !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
static void FrameHash(int w, int h) {
    static FILE* out;
    static const char* dir;
    static int step, state; // state 0: not read yet, 1: off, 2: on
    static unsigned frame;
    if (!state) {
        const char* path = SDL_getenv("PSYZ_FRAME_HASH");
        const char* dump = SDL_getenv("PSYZ_FRAME_DUMP");
        out = path ? fopen(path, "w") : NULL;
        state = out ? 2 : 1;
        if (dump && (step = atoi(dump)) > 0 && (dir = strchr(dump, ','))) {
            dir++;
        }
    }
    if (state == 1 || w <= 0 || h <= 0) {
        return;
    }
    u8* px = malloc((size_t)w * h * 4);
    if (!px) {
        return;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Uint64 hash = 14695981039346656037ull;
    for (size_t i = 0; i < (size_t)w * h * 4; i++) {
        if ((i & 3) != 3) { // the window alpha has no meaning
            hash = (hash ^ px[i]) * 1099511628211ull;
        }
    }
    fprintf(out, "%u %dx%d %016llx\n", frame, w, h, (unsigned long long)hash);
    fflush(out);
    if (dir && frame % (unsigned)step == 0) {
        char name[512];
        snprintf(name, sizeof(name), "%s/%06u.ppm", dir, frame);
        FILE* f = fopen(name, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; y--) {
                for (int x = 0; x < w; x++) {
                    fwrite(px + ((size_t)y * w + x) * 4, 1, 3, f);
                }
            }
            fclose(f);
        }
    }
    free(px);
    frame++;
}
#else
#define FrameHash(w, h) ((void)0)
#endif

// GPU time per pass (Psyz_PresentTimes). One GL_TIME_ELAPSED query can be
// active at a time, so the passes follow each other. The results are read
// after the swap, some frames later, and never waited for.
#define GPU_TIME_ELAPSED 0x88BF // core in 3.3, EXT_disjoint_timer_query in ES
#define GPU_RING 8
#define GPU_SERIAL_EVERY 8
static struct {
    GLuint q[GPU_RING][PSYZ_GPU_PASSES];
    bool pending[GPU_RING][PSYZ_GPU_PASSES];
    unsigned slot, frame;
    int active; // pass + 1 of the open query, 0: none
    bool mode;  // Psyz_GpuTimers
    int state;  // 0 not probed, 1 queries work, 2 no timer
    // the calibration, kept over Gpu_Reset
    float ratio;  // 0 before it
    bool rejected; // the ratio says the queries do not cover the draws
} gpu;

#ifdef __SWITCH__
// nouveau stamps TIME_ELAPSED before pixel shading: without a barrier a pass
// of one heavy draw reads near 0. ES 3.1, and the context asks for 3.0
#define GPU_BARRIER_BIT 0x00000400 // GL_FRAMEBUFFER_BARRIER_BIT
static void (*gpu_barrier)(GLbitfield);
#endif

static void Gpu_FindBarrier(void) {
#ifdef __SWITCH__
    if (!gpu_barrier && sdl3_window) {
        GLint major = 0, minor = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);
        glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (major * 10 + minor >= 31) {
            gpu_barrier =
                (void (*)(GLbitfield))SDL_GL_GetProcAddress("glMemoryBarrier");
        }
    }
    pt.gpu_barrier = gpu_barrier != NULL;
#endif
}

static void Gpu_Barrier(void) {
#ifdef __SWITCH__
    if (gpu_barrier) {
        gpu_barrier(GPU_BARRIER_BIT);
    }
#endif
}

static void Gpu_Detect(void) {
    if (gpu.state || !sdl3_window) {
        return;
    }
    bool usable = !gpu.rejected;
#ifdef __SWITCH__
    Gpu_FindBarrier();
    usable = usable && gpu_barrier;
#endif
    if (!usable) {
        gpu.state = 2;
        return;
    }
    while (glGetError() != GL_NO_ERROR) {
    }
    glGenQueries(GPU_RING * PSYZ_GPU_PASSES, &gpu.q[0][0]);
    glBeginQuery(GPU_TIME_ELAPSED, gpu.q[0][0]);
    gpu.state = glGetError() == GL_NO_ERROR ? 1 : 2;
    if (gpu.state == 1) {
        glEndQuery(GPU_TIME_ELAPSED);
    } else {
        glDeleteQueries(GPU_RING * PSYZ_GPU_PASSES, &gpu.q[0][0]);
    }
}

// no timer: the frames that Gpu_Serial samples
static bool Gpu_SerialFrame(void) {
    return gpu.mode && gpu.state == 2 && gpu.frame % GPU_SERIAL_EVERY == 0;
}

// without a timer: the GPU time since `from`, as a glFinish sees it
static void Gpu_Serial(int pass, Uint64 from) {
    const Uint64 t0 = SDL_GetPerformanceCounter();
    glFinish();
    pt.finish_us += Pt_Us(t0);
    pt.gpu_us[pass] += Pt_Us(from);
    pt.gpu_n[pass]++;
}

// ends the open pass and starts `pass`, -1: none
static void Gpu_Pass(int pass) {
    // a late result keeps its query: that pass is not measured this time
    const bool begin = pass >= 0 && gpu.mode && gpu.state == 1 &&
                       !gpu.pending[gpu.slot][pass];
    // before a query ends, and before one begins after unmeasured work
    if (gpu.active || begin) {
        Gpu_Barrier();
    }
    if (gpu.active) {
        glEndQuery(GPU_TIME_ELAPSED);
        gpu.pending[gpu.slot][gpu.active - 1] = true;
        gpu.active = 0;
    }
    if (begin) {
        glBeginQuery(GPU_TIME_ELAPSED, gpu.q[gpu.slot][pass]);
        gpu.active = pass + 1;
    }
}

// after the swap: the next slot, and the results that are at least 3 presents
// old (asking about a newer one can make a driver submit early)
static void Gpu_Collect(void) {
    gpu.frame++;
    if (!gpu.mode) {
        return;
    }
    Gpu_Detect();
    if (gpu.state != 1) {
        return;
    }
    gpu.slot = (gpu.slot + 1) % GPU_RING;
    for (int age = GPU_RING; age >= 3; age--) {
        const unsigned s = (gpu.slot + GPU_RING - age) % GPU_RING;
        for (int p = 0; p < PSYZ_GPU_PASSES; p++) {
            GLuint ready = 0, ns = 0;
            if (!gpu.pending[s][p]) {
                continue;
            }
            glGetQueryObjectuiv(gpu.q[s][p], GL_QUERY_RESULT_AVAILABLE, &ready);
            if (!ready) {
                continue;
            }
            glGetQueryObjectuiv(gpu.q[s][p], GL_QUERY_RESULT, &ns);
            pt.gpu_us[p] += ns * (gpu.ratio > 0 ? gpu.ratio : 1) / 1000;
            pt.gpu_n[p]++;
            gpu.pending[s][p] = false;
        }
    }
}

// the context goes away: the query names go with it
static void Gpu_Reset(void) {
    const bool mode = gpu.mode, rejected = gpu.rejected;
    const float ratio = gpu.ratio;
    Gpu_Pass(-1);
    if (gpu.state == 1) {
        glDeleteQueries(GPU_RING * PSYZ_GPU_PASSES, &gpu.q[0][0]);
    }
    memset(&gpu, 0, sizeof(gpu));
    gpu.mode = mode;
    gpu.ratio = ratio;
    gpu.rejected = rejected;
}

void Psyz_GpuTimers(bool on) {
    Gpu_FindBarrier();
    if (on && !gpu.mode) {
        memset(gpu.pending, 0, sizeof(gpu.pending)); // old results: drop
    }
    gpu.mode = on; // the open query ends at the next present
}

// what PsyzPresentTimes.gpu_timer reports
static int Gpu_TimerKind(void) {
    return !gpu.mode ? 0 : gpu.state == 1 ? 1 : 2;
}

void Psyz_GpuTimerCalibrate(void) {
    // heavy pixels, few draws: a timer that does not wait for them shows
    static const char body[] =
        "out vec4 o_color;\n"
        "void main() {\n"
        "    vec2 v = gl_FragCoord.xy * 0.001;\n"
        "    for (int i = 0; i < 64; i++) v = sin(v.yx * 1.7 + 0.3);\n"
        "    o_color = vec4(v, 0.0, 0.5);\n"
        "}\n";
    enum { W = 1280, H = 720 };
    Gpu_Detect();
    pt.gpu_timer = Gpu_TimerKind();
    pt.gpu_ratio = gpu.ratio > 0 ? gpu.ratio : 1;
    if (gpu.state != 1 || gpu.ratio > 0) {
        return;
    }
    const int open = gpu.active;
    Gpu_Pass(-1);
    GLint fbo, program, vao, tex, vp[4];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex);
    glGetIntegerv(GL_VIEWPORT, vp);
    const GLboolean blend = glIsEnabled(GL_BLEND);
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint bf[4];
    glGetIntegerv(GL_BLEND_SRC_RGB, &bf[0]);
    glGetIntegerv(GL_BLEND_DST_RGB, &bf[1]);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &bf[2]);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &bf[3]);

    const GLuint vs = Init_CompileShader(fx_vert, GL_VERTEX_SHADER);
    const GLuint fs = Init_CompileShader(body, GL_FRAGMENT_SHADER);
    const GLuint own_program = glCreateProgram();
    glAttachShader(own_program, vs);
    glAttachShader(own_program, fs);
    glLinkProgram(own_program);
    GLuint own_tex, own_fbo, own_vao, query;
    glGenTextures(1, &own_tex);
    glBindTexture(GL_TEXTURE_2D, own_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &own_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, own_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, own_tex, 0);
    glGenVertexArrays(1, &own_vao);
    glBindVertexArray(own_vao);
    glUseProgram(own_program);
    glViewport(0, 0, W, H);
    // blended: a driver must not skip the draws under the last one
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_SCISSOR_TEST);
    glGenQueries(1, &query);
    // not measured: a driver may compile the shader and make the texture at
    // the first draw, which the clock sees and the query does not
    glDrawArrays(GL_TRIANGLES, 0, 3);
    float measured = 0;
    for (int draws = 1;; draws *= 2) {
        glFinish();
        const Uint64 t0 = SDL_GetPerformanceCounter();
        Gpu_Barrier();
        glBeginQuery(GPU_TIME_ELAPSED, query);
        for (int i = 0; i < draws; i++) {
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        Gpu_Barrier();
        glEndQuery(GPU_TIME_ELAPSED);
        glFinish();
        const float us = Pt_Us(t0);
        GLuint ns = 0;
        glGetQueryObjectuiv(query, GL_QUERY_RESULT, &ns);
        if (us >= 20000 || draws >= 64) {
            measured = ns ? us * 1000 / ns : 0;
            break;
        }
    }
#ifdef __SWITCH__
    // Tegra ticks are 625/384 ns: anything else, the wait is missing
    gpu.rejected = measured < 1.5f || measured > 1.8f;
    gpu.ratio = gpu.rejected ? 1 : measured;
#else
    // far from 1, the query did not cover the draws (llvmpipe): raw values
    gpu.ratio = measured > 0.5f && measured < 4 ? measured : 1;
#endif
    pt.gpu_ratio = gpu.ratio;
    pt.gpu_measured = measured;
    if (gpu.rejected) {
        glDeleteQueries(GPU_RING * PSYZ_GPU_PASSES, &gpu.q[0][0]);
        gpu.state = 2;
        pt.gpu_timer = Gpu_TimerKind();
    }
    glDeleteQueries(1, &query);
    glDeleteVertexArrays(1, &own_vao);
    glDeleteFramebuffers(1, &own_fbo);
    glDeleteTextures(1, &own_tex);
    glDeleteProgram(own_program);
    glDeleteShader(vs);
    glDeleteShader(fs);

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glUseProgram(program);
    glBindVertexArray(vao);
    glBindTexture(GL_TEXTURE_2D, tex);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glBlendFuncSeparate(bf[0], bf[1], bf[2], bf[3]);
    if (!blend) {
        glDisable(GL_BLEND);
    }
    if (scissor) {
        glEnable(GL_SCISSOR_TEST);
    }
    if (open) {
        Gpu_Pass(open - 1);
    }
}

static void PlatformBackend_Present(void) {
    if (!sdl3_window && !InitPlatform()) {
        return;
    }
    const Uint64 present_t0 = SDL_GetPerformanceCounter();
    // without a timer query: every 8th present, each pass ends in a glFinish
    const bool serial = Gpu_SerialFrame();
    if (serial) { // the game pass: the GPU work still left at present
        Gpu_Serial(PSYZ_GPU_GAME, present_t0);
    }
    Gpu_Pass(PSYZ_GPU_PICTURE);
    Fx_PresetSync();

    VideoLayout layout = ResolveVideoLayout();
    const bool native_present =
        layout.native && !display_rgb24 && !debug_show_vram && disp_on;
    int fb_index = -1;
    if (native_present) {
        fb_index = FindFbByOrigin(display_area.x, display_area.y);
        if (fb_index >= 0 && !PrepareCanvas(&layout, fb_index)) {
            fb_index = -1;
        }
    } else {
        SyncCanvasesForRead();
    }
    bool use_rgb24 =
        display_rgb24 && !debug_show_vram && disp_on && PrepareRgb24();
    const int n = use_rgb24 ? 1 : (int)internal_res;
    glBindFramebuffer(
        GL_READ_FRAMEBUFFER, use_rgb24 ? rgb24_fbo : GetDrawFbo());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);

    SDL_Rect src = {display_area.x, display_area.y, display_size.x,
                    display_size.y};
    if (use_rgb24) {
        src.x = 0;
        src.y = 0;
    }
    float game_aspect =
        GetCurrentGameAspectRatio(display_size.x, display_size.y);
    if (debug_show_vram) {
        src = (SDL_Rect){0, 0, VRAM_W, VRAM_H};
        game_aspect = (float)VRAM_W / (float)VRAM_H;
    }

    WndSize win;
    SDL_GetWindowSizeInPixels(sdl3_window, &win.w, &win.h);
    SDL_Rect dst = FitGameToWindow(game_aspect, win);
    // Psyz_VideoSetScale(n > 0) without a resolution: the largest integer
    // scale up to n that fits, so every fb row is whole window rows (and
    // every column too in PSYZ_ASPECT_SQUARE)
    if (!layout.native && !debug_show_vram && video_scale > 0 &&
        display_size.y > 0) {
        int k = MIN(win.h / display_size.y, video_scale), w = 0;
        while (k > 0 &&
               (w = (int)(display_size.y * k * game_aspect + 0.5f)) > win.w) {
            k--;
        }
        if (k > 0) {
            dst = (SDL_Rect){(win.w - w) / 2, (win.h - display_size.y * k) / 2,
                             w, display_size.y * k};
        }
    }

    glViewport(0, 0, win.w, win.h);
    glClearColor(0, 0, 0, 1);
    const Uint64 acquire_t0 = SDL_GetPerformanceCounter();
    glClear(GL_COLOR_BUFFER_BIT);
    pt.acquire_us += Pt_Us(acquire_t0);
    const Uint64 picture_t0 = SDL_GetPerformanceCounter();

    // a covered game picture is not drawn, but it counts as shown
    under_covered = underlay_covers_cb && underlay_covers_cb(win.w, win.h);
    if (under_covered) {
        PlatformBackend_SkipPresent();
        glslp.filled = false; // a preset's history: filled again next time
    }

    if (native_present) {
        if (fb_index >= 0) {
            const SDL_Rect p = GetCanvasPresentRect(&layout, win.w, win.h);
            const int cw = layout.canvas.w * (int)canvas_res;
            const int ch = layout.canvas.h * (int)canvas_res;
            if (under_covered) {
            } else if (Fx_Present(
                           canvas_fbo[fb_index], (SDL_Rect){0, 0, cw, ch},
                           layout.canvas.w, layout.canvas.h,
                           (SDL_Rect){p.x, win.h - p.y - p.h, p.w, p.h})) {
                if (hd_over_count) {
                    Hd_OverAfterFx(fb_index, (SDL_Rect){p.x, win.h - p.y - p.h,
                                                        p.w, p.h});
                }
            } else {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, canvas_fbo[fb_index]);
                glBlitFramebuffer(
                    0, ch, cw, 0, p.x, win.h - p.y - p.h, p.x + p.w,
                    win.h - p.y, GL_COLOR_BUFFER_BIT,
                    present_linear ? GL_LINEAR : GL_NEAREST);
                if (hd_over_count) {
                    Hd_DrawOver(fb_index, 0,
                                (SDL_Rect){p.x, win.h - p.y - p.h, p.w, p.h});
                }
            }
            Late_Draw(fb_index, (SDL_Rect){p.x, win.h - p.y - p.h, p.w, p.h},
                      (SDL_Rect){0, 0, canvas_size.w, canvas_size.h}, false);
        }
    } else if (disp_on) {
        if (!under_covered &&
            (debug_show_vram ||
             !Fx_Present(use_rgb24 ? rgb24_fbo : GetDrawFbo(),
                         (SDL_Rect){src.x * n, src.y * n, src.w * n, src.h * n},
                         src.w, src.h, dst))) {
            glBlitFramebuffer(
                src.x * n, (src.y + src.h) * n, (src.x + src.w) * n, src.y * n,
                dst.x, dst.y, dst.x + dst.w, dst.y + dst.h, GL_COLOR_BUFFER_BIT,
                GL_NEAREST);
        }
        if (!use_rgb24 && !debug_show_vram) {
            Late_Draw(-1, dst, src, false);
        }
    }
    if (fb_index < 0) {
        hd_over_count = 0;
    }
    pt.picture_us += Pt_Us(picture_t0);
    if (serial) {
        Gpu_Serial(PSYZ_GPU_PICTURE, picture_t0);
    }
    Gpu_Pass(PSYZ_GPU_MAP);
    const Uint64 underlay_t0 = SDL_GetPerformanceCounter();
    if (underlay_cb) {
        underlay_cb(win.w, win.h);
    }
    pt.underlay_us += Pt_Us(underlay_t0);
    if (serial) {
        Gpu_Serial(PSYZ_GPU_MAP, underlay_t0);
    }
    Gpu_Pass(PSYZ_GPU_REST);
    const Uint64 overlay_t0 = SDL_GetPerformanceCounter();
    Late_DrawScreen(win.w, win.h);
    if (overlay_frame_cb) {
        overlay_frame_cb();
    }
    pt.overlay_us += Pt_Us(overlay_t0);
    FrameHash(win.w, win.h);
    if (serial) {
        Gpu_Serial(PSYZ_GPU_REST, overlay_t0);
    }
    Gpu_Pass(-1);
    bool finish = true;
#ifdef __SWITCH__
    // the swap queues the buffer behind its GPU work; only a run without a
    // limit needs the CPU to wait for it
    finish = want_finish || !use_driver_vsync;
#endif
    const Uint64 fin0 = SDL_GetPerformanceCounter();
    if (finish) {
        glFinish(); // fix: black screen on Windows+Nvidia
        pt.finish_us += Pt_Us(fin0);
    }
    finish_time = SDL_GetPerformanceCounter(); // without it: before the swap
    SDL_GL_SwapWindow(sdl3_window);
    const Uint64 swap_t1 = SDL_GetPerformanceCounter();
    pt.swap_us += (float)GetElapsedMicroseconds(finish_time, swap_t1);
    if (pt_pad_read) {
        pt.input_us = (float)GetElapsedMicroseconds(pt_pad_read, swap_t1);
        pt_pad_read = 0;
    }
    pt.presents++;
    pt.finish = finish;
    pt.internal_res = (int)internal_res;
    pt.canvas_w = canvas_size.w;
    pt.canvas_h = canvas_size.h;
    pt.window_w = win.w;
    pt.window_h = win.h;
    pt.shader = Fx_Active() ? Psyz_Shader : 0;
    Gpu_Collect();
    pt.gpu_timer = Gpu_TimerKind();
    pt.gpu_ratio = gpu.ratio > 0 ? gpu.ratio : 1;
    if (!pt.gl_renderer) {
        pt.gl_renderer = (const char*)glGetString(GL_RENDERER);
        pt.gl_version = (const char*)glGetString(GL_VERSION);
    }
    Hd_StatsFrame(present_t0, last_frame_time, fin0, finish_time, swap_t1,
                  internal_res);

    // after the swap: the shown frame keeps its canvas, the next frame draws
    // a fresh one at the new resolution (no frame with black side bars)
    Hd_EndFrame();
    if (!hd_keep.on && keep_tex) {
        glDeleteFramebuffers(1, &keep_fbo);
        glDeleteTextures(1, &keep_tex);
        keep_fbo = keep_tex = 0;
        keep_w = keep_h = 0;
    }
    hd_frame++;
    ApplyPendingInternalRes();
    if (hd_recent > 0) {
        hd_recent--;
    }

    BindDrawFbo();
    glBindTexture(GL_TEXTURE_2D, vram_texture);
    glViewport(0, 0, VRAM_W, VRAM_H);
    glEnable(GL_SCISSOR_TEST);
    Gpu_Pass(PSYZ_GPU_GAME);
}

static void QuitPlatform(void) {
    Hd_WaitDecoders();
    Sdl3Common_Shutdown();
    if (overlay_destroy_cb) {
        overlay_destroy_cb();
    }
    if (glContext) {
        SDL_GL_DestroyContext(glContext);
        glContext = NULL;
    }
    memset(&pu, 0, sizeof(pu)); // a new context has none of these names
    if (sdl3_window) {
        SDL_DestroyWindow(sdl3_window);
        sdl3_window = NULL;
        is_window_visible = false;
    }
    SDL_Quit();
    is_platform_initialized = false;
    is_platform_init_successful = false;
}

void ResetPlatform(void) {
    cur_tpage = 0;
    cur_flip = 0;
    if (shader_program) {
        glDeleteProgram(shader_program);
        glDeleteProgram(flat_shader.program);
        shader_program = 0;
    }
    if (vram_texture) {
        glDeleteTextures(1, &vram_texture);
        vram_texture = 0;
    }
    if (vram_fbo) {
        glDeleteFramebuffers(1, &vram_fbo);
        vram_fbo = 0;
    }
    glDeleteFramebuffers(1, &vram_points_fbo);
    vram_points_fbo = 0;
    glDeleteProgram(pu.program);
    glDeleteVertexArrays(1, &pu.vao);
    glDeleteBuffers(1, &pu.vbo);
    if (scratch_texture) {
        glDeleteTextures(1, &scratch_texture);
        scratch_texture = 0;
    }
    if (scratch_fbo) {
        glDeleteFramebuffers(1, &scratch_fbo);
        scratch_fbo = 0;
    }
    if (scaled_vram_texture) {
        glDeleteTextures(1, &scaled_vram_texture);
        scaled_vram_texture = 0;
    }
    if (scaled_vram_fbo) {
        glDeleteFramebuffers(1, &scaled_vram_fbo);
        scaled_vram_fbo = 0;
    }
    ReleaseCanvases();
    Fx_Reset();
    Gpu_Reset();
    internal_res = 1;
    glDeleteTextures(1, &rgb24_texture);
    rgb24_texture = 0;
    rgb24_dirty = true;
    glDeleteFramebuffers(1, &rgb24_fbo);
    rgb24_fbo = 0;
    free(vram_convert_buf);
    vram_convert_buf = NULL;
    vram_convert_cap = 0;
    QuitPlatform();
}

static unsigned char* AllocRgb888Region(
    GLuint fbo, int x, int y, int w, int h) {
    if (vram_fbo == 0) {
        ERRORF("FBO not initialized");
        return NULL;
    }

    unsigned char* pixels = malloc((size_t)w * h * 3);
    if (!pixels) {
        return NULL;
    }

    while (glGetError() != GL_NO_ERROR) {
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);

    size_t count = (size_t)w * h;
    u8* rgba = GetVramConvertBuffer(count * 4);
    if (!rgba) {
        free(pixels);
        return NULL;
    }
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    for (size_t i = 0; i < count; i++) {
        pixels[i * 3 + 0] = rgba[i * 4 + 0];
        pixels[i * 3 + 1] = rgba[i * 4 + 1];
        pixels[i * 3 + 2] = rgba[i * 4 + 2];
    }

    GLenum err = glGetError();
    if (err != GL_NO_ERROR) {
        ERRORF("glReadPixels failed: 0x%X (x=%d, y=%d, w=%d, h=%d)", err, x, y,
               w, h);
        free(pixels);
        return NULL;
    }

    return pixels;
}

unsigned char* Psyz_VideoAllocCapturedFrame(int* w, int* h) {
    VideoLayout layout = ResolveVideoLayout();
    int fb_index = layout.native && !display_rgb24 && vram_fbo
                       ? FindFbByOrigin(display_area.x, display_area.y)
                       : -1;
    if (fb_index >= 0 && PrepareCanvas(&layout, fb_index)) {
        *w = layout.canvas.w * (int)canvas_res;
        *h = layout.canvas.h * (int)canvas_res;
        Draw_FlushBuffer();
        return AllocRgb888Region(canvas_fbo[fb_index], 0, 0, *w, *h);
    }
    SyncCanvasesForRead();
    *w = display_size.x;
    *h = display_size.y;
    return display_rgb24
               ? AllocRgb24Region(display_area.x, display_area.y, *w, *h)
               : AllocRgb888Region(
                     vram_fbo, display_area.x, display_area.y, *w, *h);
}

unsigned char* Psyz_VideoAllocVramDump(int* w, int* h) {
    SyncCanvasesForRead();
    *w = VRAM_W;
    *h = VRAM_H;
    return AllocRgb888Region(vram_fbo, 0, 0, VRAM_W, VRAM_H);
}

unsigned Psyz_VideoGetInternalResolution(void) { return internal_res; }

int Psyz_VideoSetInternalResolution(unsigned multiplier) {
    if (multiplier > PSYZ_INTERNAL_RES_MAX) {
        WARNF("internal resolution %dx exceeds maximum value of %dx",
              multiplier, PSYZ_INTERNAL_RES_MAX);
        return -1;
    }
    internal_res_auto = multiplier == PSYZ_INTERNAL_RES_AUTO;
    set_internal_res = internal_res_auto ? 1 : multiplier;
    if (sdl3_window && is_platform_init_successful) {
        ApplyPendingInternalRes();
    }
    return 0;
}

static void UpdateScissor(void) {
    int width = draw_area_end.x - draw_area_start.x + 1;
    int height = draw_area_end.y - draw_area_start.y + 1;
    if (width <= 0 || height <= 0) {
        // Draw_SetAreaStart gets called before Draw_SetAreaEnd, it happens
        // that either width or height are zero. Just ignore the call.
        return;
    }

    if (!sdl3_window && !InitPlatform()) {
        return;
    }
    Draw_FlushBuffer();

    int sx = draw_area_start.x * internal_res;
    int sy = draw_area_start.y * internal_res;
    int sw = width * internal_res;
    int sh = height * internal_res;
    glEnable(GL_SCISSOR_TEST);
    glScissor(sx, sy, sw, sh);
    scissor_rect =
        (SDL_Rect){draw_area_start.x, draw_area_start.y, width, height};
}
static void ApplyDisplayPendingChanges() {
    if (!sdl3_window && !InitPlatform()) {
        return;
    }
    ApplyPendingInternalRes();
    if (cur_display_size.x != display_size.x ||
        cur_display_size.y != display_size.y || !is_window_visible) {
#ifndef PLATFORM_WEB
        if (!is_window_visible) {
            SetWindowSizeInPixels(DEFAULT_FRONT_W, DEFAULT_FRONT_H);
        }
#endif

        cur_display_size = display_size;
        glUniform2f(
            uniform_resolution, (float)display_size.x, (float)display_size.y);
        BindDrawFbo();
    }
    if (!is_window_visible) {
#ifndef PLATFORM_IOS
        ApplyPendingFullscreen();
#endif
        SDL_ShowWindow(sdl3_window);
        is_window_visible = true;
#ifdef __APPLE__
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
        }
        SDL_GL_SwapWindow(sdl3_window);
#endif
    }
}

void Draw_Reset() { NOT_IMPLEMENTED; }

void Draw_DisplayEnable(unsigned int on) {
    disp_on = on;
    if (on) {
        ApplyDisplayPendingChanges();
    }
}

void Draw_DisplayArea(unsigned int x, unsigned int y) {
    if (display_area.x != (int)x || display_area.y != (int)y)
        rgb24_dirty = true;
    display_area.x = (GLint)x;
    display_area.y = (GLint)y;

    Draw_FlushBuffer();
    bool replaced;
    int fb_index = AddFbOrigin((int)x, (int)y, &replaced);
    if (replaced) {
        SyncCanvasToVram(fb_index);
        DiscardCanvas(fb_index);
    }
    ApplyDisplayPendingChanges();
    BindDrawFbo();
}

void Draw_DisplayHorizontalRange(unsigned int start, unsigned int end) {
    set_disp_horiz = (int)(end - start) / 10;
    ApplyDisplayPendingChanges();
}

void Draw_DisplayVerticalRange(unsigned int start, int unsigned end) {
    (void)start;
    (void)end;
}

void Draw_SetDisplayMode(DisplayMode* mode) {
    bool previous_rgb24 = display_rgb24;
    GLposi previous_size = display_size;
    // TODO the interlace flag is ignored
    display_rgb24 = mode->rgb24;
    if (mode->reversed) {
        WARNF("reverse mode not supported");
    }
    if (mode->horizontal_resolution_384) {
        display_size.x = 384;
    } else {
        switch (mode->horizontal_resolution) {
        case 0:
            display_size.x = 256;
            break;
        case 1:
            display_size.x = 320;
            break;
        case 2:
            display_size.x = 512;
            break;
        case 3:
            display_size.x = 640;
            break;
        default:
            break;
        }
    }
    display_size.y = mode->vertical_resolution ? 480 : 240;
    if (previous_rgb24 != display_rgb24 || previous_size.x != display_size.x ||
        previous_size.y != display_size.y) {
        rgb24_dirty = true;
    }
    fb_size.w = display_size.x;
    fb_size.h = display_size.y;
    ApplyDisplayPendingChanges();

    double new_target_fps = mode->pal ? VSYNC_PAL : VSYNC_NTSC;
    if (new_target_fps != target_frame_rate) {
        UpdateTargetFramerate(new_target_fps);
    }
}

#ifdef __EMSCRIPTEN__
void glGetBufferSubData(
    GLenum target, GLintptr offset, GLsizeiptr size, void* data);
#endif

int Draw_ExequeSync() {
    if (!n_readbacks) {
        return 0;
    }
    const Uint64 sync_t0 = SDL_GetPerformanceCounter();
    size_t gpu_bytes = 0; // the PBO up to the last GPU readback
    for (int i = 0; i < n_readbacks; i++) {
        const Readback* r = &readbacks[i];
        if (!r->ram) {
            gpu_bytes = r->offset + (size_t)r->w * r->h * 4;
        }
    }
    const u8* map = NULL;
    if (gpu_bytes) {
        // WebGL forbids blocking waits, glGetBufferSubData waits instead
#ifndef __EMSCRIPTEN__
        while (glClientWaitSync(readback_fence, GL_SYNC_FLUSH_COMMANDS_BIT,
                                1000000000) == GL_TIMEOUT_EXPIRED) {
        }
#endif
        glDeleteSync(readback_fence);
        readback_fence = 0;
        glBindBuffer(GL_PIXEL_PACK_BUFFER, readback_pbo);
#ifdef __EMSCRIPTEN__
        u8* copy = GetVramConvertBuffer(gpu_bytes);
        if (copy) {
            glGetBufferSubData(
                GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)gpu_bytes, copy);
        }
        map = copy;
#else
        map = glMapBufferRange(
            GL_PIXEL_PACK_BUFFER, 0, (GLsizeiptr)gpu_bytes, GL_MAP_READ_BIT);
#endif
        if (!map) {
            ERRORF("failed to map the readback buffer");
        }
    }
    for (int i = 0; i < n_readbacks; i++) {
        const Readback* r = &readbacks[i];
        if (r->ram) {
            memcpy(r->dst, ram_readbacks + r->offset / 4,
                   (size_t)r->w * r->h * 2);
        } else if (map) {
            ConvertRgba8888ToRgb5551(
                map + r->offset, (u16*)r->dst, (size_t)r->w * r->h);
        }
    }
    if (gpu_bytes) {
#ifndef __EMSCRIPTEN__
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
#endif
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    n_readbacks = 0;
    readback_used = 0;
    pt.sync_us += Pt_Us(sync_t0);
    return 0;
}

static unsigned int VAO = -1, VBO = -1, EBO = -1;

// One ring for all vertex and index data: each upload goes behind the last
// one, so it never writes bytes that a pending draw reads (the driver would
// copy or wait). Full: orphan the storage and start at 0 again. GLES 3.0 has
// no base vertex: the offset is added to a copy of the indices, which keeps
// the vertex attribute pointers as Draw_InitBuffer set them
#define STREAM_VERTICES LATE_VERTICES
#define STREAM_INDICES LATE_INDICES
static int stream_nv, stream_ni;
static int stream_first; // the first index of the last upload, DrawIndices

static void Stream_Orphan(void) {
    glBufferData(GL_ARRAY_BUFFER, sizeof(Vertex) * STREAM_VERTICES, NULL,
                 GL_STREAM_DRAW);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 sizeof(unsigned short) * STREAM_INDICES, NULL, GL_STREAM_DRAW);
    stream_nv = stream_ni = 0;
}

// VAO, VBO and EBO must be bound; i holds indices into v
static void Stream_Upload(
    const Vertex* v, int nv, const unsigned short* i, int ni) {
    static unsigned short rebased[STREAM_INDICES];
    const Uint64 buffer_t0 = SDL_GetPerformanceCounter();
    if (stream_nv + nv > STREAM_VERTICES || stream_ni + ni > STREAM_INDICES) {
        Stream_Orphan();
    }
    for (int k = 0; k < ni; k++) {
        rebased[k] = (unsigned short)(i[k] + stream_nv);
    }
    glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)sizeof(Vertex) * stream_nv,
                    (GLsizeiptr)sizeof(Vertex) * nv, v);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER,
                    (GLintptr)sizeof(*rebased) * stream_ni,
                    (GLsizeiptr)sizeof(*rebased) * ni, rebased);
    stream_first = stream_ni;
    stream_nv += nv;
    stream_ni += ni;
    pt.buffer_us += Pt_Us(buffer_t0);
}

static void Draw_InitBuffer() {
    glGenVertexArrays(1, &VAO);
    glBindVertexArray(VAO);

    glGenBuffers(1, &VBO);
    glBindBuffer(GL_ARRAY_BUFFER, VBO);

    glGenBuffers(1, &EBO);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, EBO);
    Stream_Orphan();

    glVertexAttribPointer(
        0, 2, GL_SHORT, GL_FALSE, sizeof(Vertex), (void*)offsetof(Vertex, x));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_UNSIGNED_SHORT, GL_FALSE, sizeof(Vertex),
                          (void*)offsetof(Vertex, u));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex),
                          (void*)offsetof(Vertex, r));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(Vertex),
                          (void*)offsetof(Vertex, twin));
    glEnableVertexAttribArray(3);
    glBindVertexArray(0);
}

static void Fx_BendLink(void) {
    if (!fx_bend.tried) {
        fx_bend.tried = true;
        fx_bend.program = Fx_Link(fx_vert, fx_over, "hd over");
        if (fx_bend.program) {
            glUseProgram(fx_bend.program);
            glUniform1i(glGetUniformLocation(fx_bend.program, "u_warp"),
                        FX_UNIT_WARP);
            fx_bend.origin =
                glGetUniformLocation(fx_bend.program, "u_origin");
            fx_bend.box = glGetUniformLocation(fx_bend.program, "u_box");
        }
    }
}

#ifndef __EMSCRIPTEN__
// nouveau makes the machine code of a program at its first draw, and that
// stalls a frame of play. So at start: build each screen shader and draw one
// pixel with it and with the game shader into an own target. The GL state stays
// as before. The presets stay as they are.
static void Fx_Warm(void) {
    const Uint64 t0 = SDL_GetPerformanceCounter();
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean blend = glIsEnabled(GL_BLEND);
    const int shader = Psyz_Shader;
    GLint draw_fbo, read_fbo, program, vao, vbo, unit, texture, vp[4];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glGetIntegerv(GL_VIEWPORT, vp);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);

    // Each screen shader presents a black 256x240 picture to the window, as in
    // play: all its passes and target formats, and no list of them here. The
    // sizes are those of the first frame, so size caches stay good for it.
    GLfloat clear[4];
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    WndSize win;
    SDL_GetWindowSizeInPixels(sdl3_window, &win.w, &win.h);
    const SDL_Rect dst =
        FitGameToWindow(GetCurrentGameAspectRatio(256, 240), win);
    GLuint tex, fbo;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 240, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(
        GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    for (int i = 0; i < FX_COUNT; i++) {
        Psyz_Shader = i + 1;
        Fx_Present(fbo, (SDL_Rect){0, 0, 256, 240}, 256, 240, dst);
    }
    Psyz_Shader = shader;
    Fx_BendLink();
#ifdef __SWITCH__
    // the scales of 720 and 1080 lines
    for (int k = 2; k <= 1 + FX_BEAMS; k++) {
        Fx_Beam(1.0f / (float)k);
    }
#endif

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glViewport(0, 0, 1, 1);
    if (VAO == -1) {
        Draw_InitBuffer();
    }
    glBindVertexArray(VAO);
    glUseProgram(shader_program);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(flat_shader.program);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (fx_bend.program) {
        glUseProgram(fx_bend.program);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read_fbo);
    glUseProgram(program);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindTexture(GL_TEXTURE_2D, texture);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glActiveTexture(unit);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    if (scissor) {
        glEnable(GL_SCISSOR_TEST);
    }
    if (blend) {
        glEnable(GL_BLEND);
    } else {
        glDisable(GL_BLEND);
    }
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    INFOF("shaders built and drawn once in %.0f ms",
          GetElapsedMicroseconds(t0, SDL_GetPerformanceCounter()) / 1000.0);
}
#endif

// a later primitive over an hd_over box keeps the canvas pixels there for
// that frame (draw order stays right)
static void Hd_OverHide(const Vertex* v, int nv) {
    int x0 = v[0].x, x1 = x0, y0 = v[0].y, y1 = y0;
    for (int i = 1; i < nv; i++) {
        x0 = MIN(x0, v[i].x);
        x1 = MAX(x1, v[i].x);
        y0 = MIN(y0, v[i].y);
        y1 = MAX(y1, v[i].y);
    }
    x0 += draw_offset.x;
    x1 += draw_offset.x;
    y0 += draw_offset.y;
    y1 += draw_offset.y;
    // the framebuffer this primitive goes to (the batch flushes on an area
    // change); entries of the other one wait for their present
    const int fb = FindFbContaining(scissor_rect.x, scissor_rect.y);
    if (hd_live.stale || hd_live.fb != fb) {
        hd_live.fb = fb;
        hd_live.stale = false;
        hd_live.x0 = hd_live.y0 = INT_MAX;
        hd_live.x1 = hd_live.y1 = INT_MIN;
        for (int i = 0; i < hd_over_count; i++) {
            const struct HdOver* o = &hd_over[i];
            if (!o->hidden && !o->shown && !o->add && o->fb == fb) {
                hd_live.x0 = MIN(hd_live.x0, o->x0);
                hd_live.y0 = MIN(hd_live.y0, o->y0);
                hd_live.x1 = MAX(hd_live.x1, o->x1);
                hd_live.y1 = MAX(hd_live.y1, o->y1);
            }
        }
    }
    if (x0 >= hd_live.x1 || hd_live.x0 >= x1 || y0 >= hd_live.y1 ||
        hd_live.y0 >= y1) {
        return;
    }
    for (int i = 0; i < hd_over_count; i++) {
        // ponytail: an additive entry stays over a later opaque primitive
        // too; split it into the canvas if such a case shows up
        if (!hd_over[i].hidden && !hd_over[i].shown && !hd_over[i].add &&
            hd_over[i].fb == fb && x0 < hd_over[i].x1 && hd_over[i].x0 < x1 &&
            y0 < hd_over[i].y1 && hd_over[i].y0 < y1) {
            // ponytail: an earlier entry that only this one overlaps stays
            // over it; draw those to the canvas too if it shows
            if (hd_over[i].shade) {
                Hd_OverToCanvas(&hd_over[i]);
            }
            hd_over[i].hidden = true;
            if (hd_over_hidden_logs < 8) {
                hd_over_hidden_logs++;
                INFOF("HD over %d,%d-%d,%d (fb %d) hidden by a primitive at "
                      "%d,%d-%d,%d",
                      hd_over[i].x0, hd_over[i].y0, hd_over[i].x1,
                      hd_over[i].y1, fb, x0, y0, x1, y1);
            }
        }
    }
}

// an HD primitive is a draw call of its own: draw order stays exact;
// primitives on the kept canvas share a batch of their own
static void Draw_EnqueuePrim(int nv, int ni) {
    if (late_cur) {
        Draw_EnqueueBuffer(nv, ni);
        return;
    }
    const bool keep = hd_keep.on && Hd_KeepMatch(vertex_cur, nv);
    const Uint64 m0 = hd_stats_on ? SDL_GetPerformanceCounter() : 0;
    const HdDraw* hd = !keep && ((hd_on && hd_count) || hd_dump_dir)
                           ? Hd_MatchPrim(vertex_cur, nv)
                           : NULL;
    if (hd_stats_on) {
        hd_st.match_ms +=
            GetElapsedMicroseconds(m0, SDL_GetPerformanceCounter()) / 1000.0;
        hd_st.hd_prims += hd != NULL;
    }
    hd_frame_prims += hd != NULL;
    // an HD primitive that is drawn over the canvas at present hides nothing:
    // its own entry comes after the earlier ones, so the order stays right.
    // Hiding the earlier entries drew them at the canvas resolution: the
    // pick-up banner strips (skewed quads whose boxes overlap) were blocky
    // a full list: this one goes into the canvas and hides as any primitive
    if (hd_over_count &&
        !(hd && hd->over && (hd_over_count < HD_OVER_MAX || !Fx_Active()))) {
        Hd_OverHide(vertex_cur, nv);
    }
    if (!hd && keep == keep_batch) {
        Draw_EnqueueBuffer(nv, ni);
        return;
    }
    if (n_vertices) {
        Vertex tv[4];
        unsigned short ti[6];
        memcpy(tv, vertex_cur, sizeof(*tv) * nv);
        for (int i = 0; i < ni; i++) {
            ti[i] = (unsigned short)(index_cur[i] - n_vertices);
        }
        Draw_FlushBuffer();
        memcpy(vertex_cur, tv, sizeof(*tv) * nv);
        memcpy(index_cur, ti, sizeof(*ti) * ni);
    }
    Draw_EnqueueBuffer(nv, ni);
    keep_batch = keep;
    if (!hd) {
        return;
    }
    hd_cur = hd;
    Draw_FlushBuffer();
    hd_cur = NULL;
}

// Psyz_VideoSetPicture: pictures of the port, drawn through the HD path
#define PICTURE_COUNT 3
static GLuint picture_tex[PICTURE_COUNT];

int Psyz_VideoSetPicture(int slot, const void* rgba, int w, int h) {
    if ((unsigned)slot >= PICTURE_COUNT || !rgba || !sdl3_window) {
        return 0;
    }
    Psyz_GpuExeque(); // the queued frame still draws the old picture
    Draw_FlushBuffer();
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {
    }
    glActiveTexture(GL_TEXTURE1);
    if (!picture_tex[slot]) {
        glGenTextures(1, &picture_tex[slot]);
    }
    glBindTexture(GL_TEXTURE_2D, picture_tex[slot]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, rgba);
    glActiveTexture(GL_TEXTURE0);
    return glGetError() == GL_NO_ERROR;
}

int Psyz_VideoDrawPicture(int slot, const short rect[4], const float map[4]) {
    if ((unsigned)slot >= PICTURE_COUNT || !picture_tex[slot] || late_cur) {
        return 0;
    }
    Draw_FlushBuffer(); // a draw call of its own
    Vertex* v = vertex_cur;
    for (int i = 0; i < 4; i++) {
        v[i].x = rect[i & 1 ? 2 : 0];
        v[i].y = rect[i & 2 ? 3 : 1];
        v[i].u = (unsigned short)(v[i].x - rect[0]);
        v[i].v = (unsigned short)(v[i].y - rect[1]);
        v[i].r = v[i].g = v[i].b = 0x80;
        v[i].a = 0xFF;
        v[i].c = 0;
        // textured: colour 0x80 is 1.0. No TPAGE_POLYGON: its half pixel shift
        // puts the samples on the texel edges, the picture stood 1 px too low
        v[i].t = 0x100;
        v[i].twin = TWIN_PACK(0xFF, 0xFF, 0, 0);
    }
    static const unsigned char quad[6] = {0, 1, 2, 1, 3, 2};
    for (int i = 0; i < 6; i++) {
        index_cur[i] = (unsigned short)(n_vertices + quad[i]);
    }
    if (hd_over_count) {
        Hd_OverHide(v, 4);
    }
    keep_batch = false;
    Draw_EnqueueBuffer(4, 6);
    const HdDraw draw = {.tex = picture_tex[slot],
                         .file = -1,
                         .map = {map[0], map[1], map[2], map[3]},
                         .clamp = {0, 0, 1, 1}};
    hd_cur = &draw;
    Draw_FlushBuffer();
    hd_cur = NULL;
    return 1;
}

// Psyz_VideoCanvasPass: a shader of the port over the canvas, which it reads
// as a texture of its own copy. It covers the draw area, as a primitive would.
static GLuint pass_tex, pass_fbo;
static int pass_w, pass_h;

int Psyz_VideoCanvasPass(
    void (*draw)(const PsyzCanvasPass* pass, void* user), void* user) {
    if (!sdl3_window || late_cur) {
        return 0;
    }
    Draw_FlushBuffer();
    const VideoLayout layout = ResolveVideoLayout();
    if (!layout.native || GetDrawGridXScale() != 1.0f) {
        return 0;
    }
    const int fb = FindFbContaining(scissor_rect.x, scissor_rect.y);
    if (fb < 0 || !PrepareCanvas(&layout, fb)) {
        return 0;
    }
    const SDL_Rect clip = MapVramToCanvas(&layout, fb, scissor_rect, 1);
    if (clip.w <= 0 || clip.h <= 0) {
        return 0;
    }
    // an empty flush does none of these
    Cells_Set(scissor_rect);
    Late_DropShown(scissor_rect);
    Hd_OverDropShown(fb);

    const int res = (int)canvas_res;
    const int tw = canvas_size.w * res;
    const int th = canvas_size.h * res;
    if (pass_w != tw || pass_h != th) {
        if (!pass_tex) {
            glGenTextures(1, &pass_tex);
            glGenFramebuffers(1, &pass_fbo);
        }
        glBindTexture(GL_TEXTURE_2D, pass_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, NULL);
        glBindFramebuffer(GL_FRAMEBUFFER, pass_fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, pass_tex, 0);
        const bool ok =
            glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        RestoreDrawTarget();
        pass_w = ok ? tw : 0;
        pass_h = ok ? th : 0;
        if (!ok) {
            return 0;
        }
    }
    const FbOrigin shift = canvas_shift[fb];
    if (hd_over_count) {
        Vertex v[4];
        for (int i = 0; i < 4; i++) {
            v[i].x = (short)(clip.x + (i & 1 ? clip.w : 0) - shift.x -
                             draw_offset.x);
            v[i].y = (short)(clip.y + (i & 2 ? clip.h : 0) - shift.y -
                             draw_offset.y);
        }
        Hd_OverHide(v, 4);
    }

    const SDL_Rect area = ScaleRect(clip, res);
    Blit(canvas_fbo[fb], area, pass_fbo, area);

    const PsyzCanvasPass pass = {
        .scene = pass_tex,
        .target = canvas_fbo[fb],
        .w = canvas_size.w,
        .h = canvas_size.h,
        .res = res,
        .x = draw_offset.x + shift.x,
        .y = draw_offset.y + shift.y,
        .clip = {clip.x, clip.y, clip.w, clip.h},
    };
    glBindFramebuffer(GL_FRAMEBUFFER, canvas_fbo[fb]);
    glViewport(0, 0, tw, th);
    glScissor(area.x, area.y, area.w, area.h);
    glDisable(GL_BLEND);
    draw(&pass, user);
    glEnable(GL_BLEND);
    glUseProgram(shader_program);
    if (VBO != -1) {
        glBindVertexArray(VAO);
    }
    InvalidateCanvas(&layout, fb, scissor_rect);
    RestoreDrawTarget();
    return 1;
}

int Draw_PushPrim(u_long* packets, int max_len) {
    int len = max_len;
    int code = (int)(*packets >> 24) & 0xFF;
    bool isPoly = !(code & 0x40);
    bool isLine = (code & 0x40) && !(code & 0x20);
    bool isTile = (code & 0x40) && (code & 0x20);
    bool isTextured = (code & TEXTURED) != 0;
    bool isGouraud = (code & GOURAUD) != 0;
    bool isShadeTex = !((code & 1) && isTextured && !isLine);
    u16 tpage = -1, clut = -1, pad2, pad3;
    Vertex* v;

    if (isTextured && PrimSamplesDirtyFb(packets, max_len, isPoly, isGouraud,
                                         cur_tpage, PendingBatchRect())) {
        Draw_FlushBuffer();
        SyncDirtyCanvases(NULL);
    }
    if (keep_batch && isLine) { // lines skip Draw_EnqueuePrim
        Draw_FlushBuffer();
    }
    // to ensure we always have space, we pretend we want to allocate a quad
    // Gouraud read-ahead can write a colour into a fifth vertex slot.
    Draw_EnsureBufferWillNotOverflow(5, 6);
    v = vertex_cur;
    if (isShadeTex) {
        v->r = (unsigned char)(*packets >> 0);
        v->g = (unsigned char)(*packets >> 8);
        v->b = (unsigned char)(*packets >> 16);
    } else {
        v->r = v->g = v->b = 0x80;
    }
    v->a = code & SEMITRANSP ? 0x80 : 0xFF;
    packets++;
    len--;
    if (isPoly) {
        if (code & TRIANGLE) {
            int wr, nVertices, nIndices;
            wr = writePacket(v++, code, len, packets, &clut);
            packets += wr;
            len -= wr;
            wr = writePacket(v++, code, len, packets, &tpage);
            packets += wr;
            len -= wr;
            wr = writePacket(v++, code, len, packets, &pad2);
            packets += wr;
            len -= wr;

            index_cur[0] = n_vertices + 0;
            index_cur[1] = n_vertices + 1;
            index_cur[2] = n_vertices + 2;
            if (code & EXTRA_VERTEX) {
                index_cur[3] = n_vertices + 1;
                index_cur[4] = n_vertices + 3;
                index_cur[5] = n_vertices + 2;
                nVertices = 4;
                nIndices = 6;
                wr = writePacket(v, code, len, packets, &pad3);
                packets += wr;
                len -= wr;
            } else {
                nVertices = 3;
                nIndices = 3;
            }
            if (isGouraud && wr == 2 + isTextured) {
                packets--;
                len++;
            }

            if (!isTextured) {
                clut = -1;
                tpage = cur_tpage | TPAGE_NOTEXTURE;
            }
            tpage |= TPAGE_POLYGON;
            if (CanPolyDither(isGouraud, isTextured, isShadeTex)) {
                tpage |= TPAGE_DITHER;
            }
            if (!isGouraud || !isShadeTex) {
                VRGBA(vertex_cur[1]) = VRGBA(vertex_cur[2]) =
                    VRGBA(vertex_cur[3]) = VRGBA(vertex_cur[0]);
            }
            if (darken && !isTextured && (code & SEMITRANSP)) {
                vertex_cur[0].a = vertex_cur[1].a = vertex_cur[2].a =
                    vertex_cur[3].a = DARKEN_ALPHA;
            }

            SET_TC_ALL(vertex_cur, tpage, clut);
            Draw_EnqueuePrim(nVertices, nIndices);
        } else {
            // shouldn't happen on a normal PSX application
            WARNF("code %02X not supported", code);
        }
    } else if (isLine) {
        bool padding = true;
        int nPoints = ((code >> 2) & 3) + 1;
        if (nPoints == 1) {
            padding = false;
            nPoints++; // don't ask, have faith
        }

        // accumulate line points first, then convert them to triangles
        short px[4], py[4];
        unsigned char cr[4], cg[4], cb[4], ca[4];
        int parsed = 0;
        cr[0] = v->r;
        cg[0] = v->g;
        cb[0] = v->b;
        ca[0] = v->a;
        for (int i = 0; len > 0 && i < nPoints; i++) {
            px[i] = s11(((short*)packets)[0]);
            py[i] = s11(((short*)packets)[1]);
            packets++;
            len--;
            parsed = i + 1;
            if (len > 0 && i + 1 < nPoints && isGouraud) {
                cr[i + 1] = ((u8*)packets)[0];
                cg[i + 1] = ((u8*)packets)[1];
                cb[i + 1] = ((u8*)packets)[2];
                ca[i + 1] = code & SEMITRANSP ? 0x80 : 0xFF;
                packets++;
                len--;
            }
        }
        if (!isGouraud) {
            for (int i = 1; i < parsed; i++) {
                cr[i] = cr[0];
                cg[i] = cg[0];
                cb[i] = cb[0];
                ca[i] = ca[0];
            }
        }
        if (padding) {
            len--;
        }

        int nSegments = parsed - 1;
        if (nSegments >= 1) {
            // for LINE_*4: 12 verts, 18 indices
            Draw_EnsureBufferWillNotOverflow(nSegments * 4, nSegments * 6);
            for (int s = 0; s < nSegments; s++) {
                short x0 = px[s];
                short y0 = py[s];
                short x1 = px[s + 1];
                short y1 = py[s + 1];
                int dx = x1 - x0;
                int dy = y1 - y0;

                // decides to thicken horizontally or vertically
                short ox, oy, ex, ey;
                if ((dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy)) {
                    ox = 0;
                    oy = 1;
                    ex = dx >= 0 ? 1 : -1;
                    ey = 0;
                } else {
                    ox = 1;
                    oy = 0;
                    ex = 0;
                    ey = dy >= 0 ? 1 : -1;
                }

                Vertex* q = vertex_cur;
                unsigned short base = n_vertices;
                q[0].x = x0;
                q[0].y = y0;
                q[1].x = (short)(x1 + ex);
                q[1].y = (short)(y1 + ey);
                q[2].x = (short)(x1 + ex + ox);
                q[2].y = (short)(y1 + ey + oy);
                q[3].x = (short)(x0 + ox);
                q[3].y = (short)(y0 + oy);
                q[0].r = cr[s];
                q[0].g = cg[s];
                q[0].b = cb[s];
                q[0].a = ca[s];
                q[3].r = cr[s];
                q[3].g = cg[s];
                q[3].b = cb[s];
                q[3].a = ca[s];
                q[1].r = cr[s + 1];
                q[1].g = cg[s + 1];
                q[1].b = cb[s + 1];
                q[1].a = ca[s + 1];
                q[2].r = cr[s + 1];
                q[2].g = cg[s + 1];
                q[2].b = cb[s + 1];
                q[2].a = ca[s + 1];
                u16 lt = cur_tpage | TPAGE_NOTEXTURE;
                if (CanLineDither()) {
                    lt |= TPAGE_DITHER;
                }
                for (int k = 0; k < 4; k++) {
                    SET_TC(&q[k], lt, -1);
                }
                index_cur[0] = base + 0;
                index_cur[1] = base + 1;
                index_cur[2] = base + 2;
                index_cur[3] = base + 0;
                index_cur[4] = base + 2;
                index_cur[5] = base + 3;
                Draw_EnqueueBuffer(4, 6);
            }
        }
    } else if (isTile) {
        int x, y, w, h, tu, tv;
        x = s11(((short*)packets)[0]);
        y = s11(((short*)packets)[1]);
        packets++;
        len--;
        if (isTextured) {
            tu = ((u8*)packets)[0];
            tv = ((u8*)packets)[1];
            clut = ((s16*)packets)[1];
            tpage = cur_tpage;
            packets++;
            len--;
        } else {
            clut = -1;
            tpage = cur_tpage | TPAGE_NOTEXTURE;
        }
        switch (code & ~3) {
        case 0x60: // TILE
        case 0x64: // SPRT
            w = ((s16*)packets)[0];
            h = ((s16*)packets)[1];
            packets++;
            len--;
            break;
        case 0x68: // TILE_1
        case 0x6C:
            w = 1;
            h = 1;
            break;
        case 0x70: // TILE_8
        case 0x74: // SPRT_8
            w = 8;
            h = 8;
            break;
        case 0x78: // TILE_16
        case 0x7C: // SPRT_16
            w = 16;
            h = 16;
            break;
        default:
            // TODO warn about unrecognized code
            break;
        }
        vertex_cur[0].x = (short)(x);
        vertex_cur[0].y = (short)(y);
        vertex_cur[1].x = (short)(x + w);
        vertex_cur[1].y = (short)(y);
        vertex_cur[2].x = (short)(x);
        vertex_cur[2].y = (short)(y + h);
        vertex_cur[3].x = (short)(x + w);
        vertex_cur[3].y = (short)(y + h);
        if (isTextured) {
            SpriteUV(vertex_cur, tu, tv, w, h);
        }
        VRGBA(vertex_cur[1]) = VRGBA(vertex_cur[2]) = VRGBA(vertex_cur[3]) =
            VRGBA(vertex_cur[0]);
        index_cur[0] = n_vertices + 0;
        index_cur[1] = n_vertices + 1;
        index_cur[2] = n_vertices + 2;
        index_cur[3] = n_vertices + 1;
        index_cur[4] = n_vertices + 3;
        index_cur[5] = n_vertices + 2;
        SET_TC_ALL(vertex_cur, tpage, clut);
        Draw_EnqueuePrim(4, 6);
    }
    return max_len - len;
}

void Draw_SetAreaStart(int x, int y) {
    draw_area_start.x = x;
    draw_area_start.y = y;
}
void Draw_SetAreaEnd(int x, int y) {
    draw_area_end.x = x;
    draw_area_end.y = y;
    UpdateScissor();
}
void Draw_SetOffset(int x, int y) {
    Draw_FlushBuffer();

    x = x % VRAM_W;
    y = y % VRAM_H;
    draw_offset.x = x;
    draw_offset.y = y;
    if (!sdl3_window) {
        InitPlatform(); // the flush sets the uniform
    }
}

void Draw_ClearImage(PS1_RECT* rect, u_char r, u_char g, u_char b) {
    if (rect->w == 0 || rect->h == 0) {
        return;
    }
    Hd_ShadowClear(rect, r, g, b);
    r = To15BitChannel(r);
    g = To15BitChannel(g);
    b = To15BitChannel(b);
    if (!sdl3_window && !InitPlatform()) {
        return;
    }
    const VideoLayout layout = ResolveVideoLayout();
    const SDL_Rect area = {rect->x, rect->y, rect->w, rect->h};
    if (!layout.native) {
        LeaveNative();
    }
    Late_DropShown(area);
    MarkRgb24Dirty(rect->x, rect->y, rect->w, rect->h);
    glClearColor((float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, 0.0f);
    glBindFramebuffer(GL_FRAMEBUFFER, vram_fbo);
    glScissor(rect->x, rect->y, rect->w, rect->h);
    glClear(GL_COLOR_BUFFER_BIT);
    if (HasSeparateDrawTarget()) {
        glBindFramebuffer(GL_FRAMEBUFFER, scaled_vram_fbo);
        glScissor(rect->x * internal_res, rect->y * internal_res,
                  rect->w * internal_res, rect->h * internal_res);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    // before UpdateScissor: its flush marks what it draws
    Cells_Clean(area);
    BindDrawFbo();
    UpdateScissor();
    for (int i = 0; layout.native && i < fb_origin_count; i++) {
        SDL_Rect fb = GetFbRect(i);
        if (SDL_HasRectIntersection(&area, &fb) && PrepareCanvas(&layout, i)) {
            const SDL_Rect c = MapVramToCanvas(&layout, i, area, 1);
            FillRect(canvas_fbo[i], ScaleRect(c, (int)canvas_res), r, g, b);
            // the pictures that are drawn after a screen shader go as well
            for (int k = 0; k < hd_over_count; k++) {
                struct HdOver* o = &hd_over[k];
                const SDL_Rect box = {
                    o->x0 + canvas_shift[i].x, o->y0 + canvas_shift[i].y,
                    o->x1 - o->x0, o->y1 - o->y0};
                o->hidden |= o->fb == i && o->shade &&
                             SDL_HasRectIntersection(&c, &box);
            }
        }
    }
}

// uploads the part of the RGBA8888 image that falls in clip
static void UploadVramPart(const PS1_RECT* rect, const u8* buf, SDL_Rect clip) {
    const SDL_Rect area = {rect->x, rect->y, rect->w, rect->h};
    SDL_Rect part;
    if (!SDL_GetRectIntersection(&area, &clip, &part)) {
        return;
    }
    const Uint64 t0 = SDL_GetPerformanceCounter();
    UploadImage(vram_texture, vram_points_fbo, part.x, part.y, buf, rect->w,
                part.x - rect->x, part.y - rect->y, part.w, part.h);
    pt.load_vram_us += Pt_Us(t0);
    MarkRgb24Dirty(part.x, part.y, part.w, part.h);
    SyncNativeVramToScaled(part.x, part.y, part.w, part.h);
}
static bool Shadow_Equals(const PS1_RECT* r, const u16* p) {
    if (r->x < 0 || r->y < 0 || r->x + r->w > VRAM_W || r->y + r->h > VRAM_H) {
        return false;
    }
    for (int y = 0; y < r->h; y++) {
        if (memcmp(&hd_shadow[(r->y + y) * VRAM_W + r->x], p + y * r->w,
                   (size_t)r->w * 2)) {
            return false;
        }
    }
    return true;
}

static void LoadImage_Upload(PS1_RECT* rect, u_long* p) {
    if (rect->w <= 0 || rect->h <= 0) {
        return;
    }
    if (rect->w * rect->h > VRAM_W * VRAM_H) {
        WARNF("rect (%d,%d %dx%d) is too large, skipping upload", rect->x,
              rect->y, rect->w, rect->h);
        return;
    }
    const SDL_Rect area = {rect->x, rect->y, rect->w, rect->h};
    const bool same = Psyz_FastVram && Cells_Match(area) &&
                      Shadow_Equals(rect, (const u16*)p);
    Hd_ShadowLoad(rect, (const u16*)p);
    if (!sdl3_window && !InitPlatform()) {
        return;
    }
    const VideoLayout layout = ResolveVideoLayout();
    const SDL_Rect vram = {0, 0, VRAM_W, VRAM_H};
    SDL_Rect clamped;
    Late_DropShown(area);
    if (!layout.native) {
        LeaveNative();
        if (!SDL_GetRectIntersection(&area, &vram, &clamped) ||
            !SDL_RectsEqual(&area, &clamped)) {
            WARNF("rect (%d,%d %dx%d) is out of bound %dx%d, clamping upload",
                  rect->x, rect->y, rect->w, rect->h, VRAM_W, VRAM_H);
        }
    }
    // VRAM holds these pixels already: no conversion, no upload. Asked again:
    // LeaveNative may have written a canvas back.
    if (same && Cells_Match(area)) {
        pt.load_same++;
        return;
    }
    size_t count = (size_t)rect->w * rect->h;
    u8* buf = GetVramConvertBuffer(count * 4);
    if (!buf) {
        Cells_Set(area);
        return;
    }
    const Uint64 convert_t0 = SDL_GetPerformanceCounter();
    ConvertRgb5551ToRgba8888((const u16*)p, buf, count);
    pt.load_convert_us += Pt_Us(convert_t0);

    // an image touching the framebuffer being drawn only writes VRAM inside
    // it and its canvas gets all of it, so the overhang keeps nearby VRAM.
    // PrepareCanvas may write an old canvas back to VRAM: call it before
    // the VRAM upload, or that old picture replaces the new image.
    int fb_index =
        layout.native ? FindFbContaining(scissor_rect.x, scissor_rect.y) : -1;
    SDL_Rect fb = fb_index >= 0 ? GetFbRect(fb_index) : vram;
    if (fb_index >= 0 && SDL_HasRectIntersection(&area, &fb)) {
        bool canvas = PrepareCanvas(&layout, fb_index);
        UploadVramPart(rect, buf, fb);
        if (canvas) {
            const Uint64 t0 = SDL_GetPerformanceCounter();
            CanvasUploadImage(&layout, fb_index, rect, buf);
            pt.load_canvas_us += Pt_Us(t0);
        }
        Cells_Set(area); // VRAM got only a part of the image
        return;
    }
    bool canvas[FB_COUNT] = {false};
    for (int i = 0; layout.native && i < fb_origin_count; i++) {
        fb = GetFbRect(i);
        canvas[i] = SDL_HasRectIntersection(&area, &fb) &&
                    PrepareCanvas(&layout, i);
    }
    UploadVramPart(rect, buf, vram);
    Cells_Clean(area);
    for (int i = 0; layout.native && i < fb_origin_count; i++) {
        if (canvas[i]) {
            const Uint64 t0 = SDL_GetPerformanceCounter();
            CanvasUploadImage(&layout, i, rect, buf);
            pt.load_canvas_us += Pt_Us(t0);
        }
    }
}

void Draw_LoadImage(PS1_RECT* rect, u_long* p) {
    const Uint64 t0 = SDL_GetPerformanceCounter();
    const float parts =
        pt.load_convert_us + pt.load_vram_us + pt.load_canvas_us;
    LoadImage_Upload(rect, p);
    Pu_End();
    const float us = Pt_Us(t0);
    pt.load_us += us;
    pt.load_other_us += us - (pt.load_convert_us + pt.load_vram_us +
                              pt.load_canvas_us - parts);
    if (rect->w > 0 && rect->h > 0) {
        pt.loads++;
        pt.load_bytes += rect->w * rect->h * 2;
    }
}
static void StoreImage_Read(PS1_RECT* rect, u_long* p);
void Draw_StoreImage(PS1_RECT* rect, u_long* p) {
    const Uint64 t0 = SDL_GetPerformanceCounter();
    StoreImage_Read(rect, p);
    pt.store_us += Pt_Us(t0);
    pt.stores++;
}

static void StoreImage_Read(PS1_RECT* rect, u_long* p) {
    if (rect->w <= 0 || rect->h <= 0) {
        return;
    }
    size_t bytes = (size_t)rect->w * rect->h * 4;
    if (bytes > READBACK_BYTES) {
        WARNF("rect %dx%d is larger than VRAM", rect->w, rect->h);
        return;
    }
    if (!sdl3_window && !InitPlatform()) {
        return;
    }
    if (n_readbacks == MAX_PENDING_STORES ||
        readback_used + bytes > READBACK_BYTES) {
        Draw_ExequeSync();
    }
    const SDL_Rect area = {rect->x, rect->y, rect->w, rect->h};
    const SDL_Rect batch = PendingBatchRect();
    if (Psyz_FastVram && Cells_Match(area) &&
        !SDL_HasRectIntersection(&area, &batch)) {
        // Draw_ExequeSync delivers it, in call order with the GPU ones
        u16* copy = ram_readbacks + readback_used / 4;
        for (int y = 0; y < rect->h; y++) {
            memcpy(copy + y * rect->w,
                   &hd_shadow[(rect->y + y) * VRAM_W + rect->x],
                   (size_t)rect->w * 2);
        }
        readbacks[n_readbacks++] = (Readback){.offset = readback_used,
                                              .w = rect->w,
                                              .h = rect->h,
                                              .dst = p,
                                              .ram = true};
        readback_used += bytes;
        pt.stores_ram++;
        return;
    }
    if (!readback_pbo) {
        glGenBuffers(1, &readback_pbo);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, readback_pbo);
        glBufferData(
            GL_PIXEL_PACK_BUFFER, READBACK_BYTES, NULL, GL_STREAM_READ);
    }
    Draw_FlushBuffer(); // flush primitives before operating with the VRAM
    SyncDirtyCanvases(&area);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, vram_fbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, readback_pbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(rect->x, rect->y, rect->w, rect->h, GL_RGBA, GL_UNSIGNED_BYTE,
                 (void*)(uintptr_t)readback_used);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    if (readback_fence) {
        glDeleteSync(readback_fence);
    }
    readback_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    readbacks[n_readbacks++] = (Readback){
        .offset = readback_used, .w = rect->w, .h = rect->h, .dst = p};
    readback_used += bytes;
    BindDrawFbo();
}

static bool EnsureScratchFbo(void) {
    if (scratch_fbo) {
        return true;
    }
    glGenTextures(1, &scratch_texture);
    glBindTexture(GL_TEXTURE_2D, scratch_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, VRAM_W, VRAM_H, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &scratch_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, scratch_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           scratch_texture, 0);
    bool ok =
        glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, vram_fbo);
    glBindTexture(GL_TEXTURE_2D, vram_texture);
    if (!ok) {
        ERRORF("scratch FBO creation failed");
        glDeleteTextures(1, &scratch_texture);
        scratch_texture = 0;
        glDeleteFramebuffers(1, &scratch_fbo);
        scratch_fbo = 0;
    }
    return ok;
}
void Draw_MoveImage(PS1_RECT* rect, unsigned int x, unsigned int y) {
    if (rect->x == x && rect->y == y) {
        return;
    }
    if (!sdl3_window && !InitPlatform()) {
        return;
    }
    Draw_FlushBuffer(); // flush primitives before operating with the VRAM

    int src_x = CLAMP(rect->x, 0, VRAM_W - 1);
    int src_y = CLAMP(rect->y, 0, VRAM_H - 1);
    int src_w = CLAMP(rect->w, 0, VRAM_W - src_x);
    int src_h = CLAMP(rect->h, 0, VRAM_H - src_y);
    int dst_x = CLAMP((int)x, 0, VRAM_W - 1);
    int dst_y = CLAMP((int)y, 0, VRAM_H - 1);
    int copy_w = CLAMP(src_w, 0, VRAM_W - dst_x);
    int copy_h = CLAMP(src_h, 0, VRAM_H - dst_y);

    if (src_x != rect->x || src_y != rect->y || src_w != rect->w ||
        src_h != rect->h || dst_x != (int)x || dst_y != (int)y ||
        copy_w != src_w || copy_h != src_h) {
        WARNF("params out of bounds: src=(%d,%d,%d,%d)->(%d,%d,%d,%d) "
              "dst=(%d,%d)->(%d,%d)",
              rect->x, rect->y, rect->w, rect->h, src_x, src_y, src_w, src_h,
              (int)x, (int)y, dst_x, dst_y);
    }

    if (copy_w <= 0 || copy_h <= 0) {
        WARNF("nothing to copy");
        return;
    }
    Hd_ShadowMove(src_x, src_y, dst_x, dst_y, copy_w, copy_h);
    const VideoLayout layout = ResolveVideoLayout();
    if (layout.native) {
        const SDL_Rect src = {src_x, src_y, copy_w, copy_h};
        for (int i = 0; hd_over_count && i < fb_origin_count; i++) {
            const SDL_Rect fb = GetFbRect(i);
            if (SDL_HasRectIntersection(&src, &fb)) {
                Hd_OverKeep(i);
            }
        }
        SyncDirtyCanvases(&src);
    } else {
        LeaveNative();
    }
    const SDL_Rect dst = {dst_x, dst_y, copy_w, copy_h};
    // a copy of pixels that hd_shadow knows stays known
    const bool known = !Cells_Any((SDL_Rect){src_x, src_y, copy_w, copy_h});

    // same-FBO blit work-around for MESA and macOS
    if (!EnsureScratchFbo()) {
        Cells_Set(dst);
        return;
    }
    glDisable(GL_SCISSOR_TEST);
    if (!RectsOverlap(src_x, src_y, dst_x, dst_y, copy_w, copy_h)) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, vram_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratch_fbo);
        glBlitFramebuffer(src_x, src_y, src_x + copy_w, src_y + copy_h, 0, 0,
                          copy_w, copy_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, scratch_fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, vram_fbo);
        glBlitFramebuffer(0, 0, copy_w, copy_h, dst_x, dst_y, dst_x + copy_w,
                          dst_y + copy_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    } else {
        // Slow-path, simulating real hardware behaviour
        // This behaviour is tested via move_image_overlap
        for (int row = 0; row < copy_h; row++) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, vram_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, scratch_fbo);
            glBlitFramebuffer(
                src_x, src_y + row, src_x + copy_w, src_y + row + 1, 0, 0,
                copy_w, 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, scratch_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, vram_fbo);
            glBlitFramebuffer(
                0, 0, copy_w, 1, dst_x, dst_y + row, dst_x + copy_w,
                dst_y + row + 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }
    SyncNativeVramToScaled(dst_x, dst_y, copy_w, copy_h);
    MarkRgb24Dirty(dst_x, dst_y, copy_w, copy_h);
    BindDrawFbo();
    glEnable(GL_SCISSOR_TEST);
    if (known) {
        Cells_Clean(dst);
    } else {
        Cells_Set(dst);
    }
    for (int i = 0; layout.native && i < fb_origin_count; i++) {
        SDL_Rect fb = GetFbRect(i);
        if (SDL_HasRectIntersection(&dst, &fb) && PrepareCanvas(&layout, i)) {
            CopyVramToCanvas(i, dst);
        }
    }
}
void Draw_ResetBuffer(void) {
    keep_batch = false;
    n_vertices = 0;
    n_indices = 0;
    vertex_cur = vertex_buf;
    index_cur = index_buf;
}

// the shader outputs alpha 0 on B-F texels and alpha 1 on opaque ones
static void SetBlendMode(BlendMode mode) {
    static BlendMode cur_mode = BLEND_ADD;
    if (mode == cur_mode) {
        return;
    }
    cur_mode = mode;
    switch (mode) {
    case BLEND_SUB:
        glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        break;
    case BLEND_SUB_OPAQUE:
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        break;
    default:
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        break;
    }
}

static void DrawIndices(int start, int end) {
    glDrawElements(GL_TRIANGLES, end - start, GL_UNSIGNED_SHORT,
                   (const GLvoid*)((uintptr_t)(stream_first + start) *
                                   sizeof(unsigned short)));
}

// the triangles in blend runs: a subtract run needs its own equation.
// offscreen: the target is VRAM, not a canvas, and can be a texture later
static void DrawRuns(
    const Vertex* vb, const unsigned short* ib, int n, bool offscreen) {
    int prim_size = 3;
    int start = 0;
    while (start < n) {
        const Vertex* v = &vb[ib[start]];
        bool need_subtract = is_subtract_abr(v);
        int end = start + prim_size;
        while (end < n) {
            v = &vb[ib[end]];
            bool next_subtract = is_subtract_abr(v);
            if (next_subtract != need_subtract) {
                break;
            }
            end += prim_size;
        }
        while (need_subtract && start < end) {
            int group_end = SubtractGroupEndIn(vb, ib, start, end);
            SetBlendMode(BLEND_SUB);
            if (is_untextured(&vb[ib[start]])) {
                if (offscreen) {
                    // PS1: it clears the mask bit (alpha), so black turns
                    // transparent
                    glBlendFuncSeparate(
                        GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ZERO);
                }
                glUseProgram(flat_shader.program);
                glUniform2fv(flat_shader.offset, 1, uni.offset);
                glUniform2fv(flat_shader.half, 1, uni.half);
                glUniform2fv(flat_shader.target, 1, uni.target);
                glUniform1f(flat_shader.flip, uni.flip);
                DrawIndices(start, group_end);
                glUseProgram(shader_program);
                if (offscreen) {
                    glBlendFuncSeparate(
                        GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
                }
            } else {
                DrawIndices(start, group_end);
                SetBlendMode(BLEND_SUB_OPAQUE);
                DrawIndices(start, group_end);
            }
            start = group_end;
        }
        SetBlendMode(BLEND_ADD);
        if (start < end) {
            DrawIndices(start, end);
            start = end;
        }
    }
}

// a flush in a late pass: the batch goes to the page, in the pixels of the
// canvas (or of VRAM) that the present maps to the window
static void Late_Capture(void) {
    struct LatePage* pg = late_cur;
    const VideoLayout layout = ResolveVideoLayout();
    struct LateBatch b = {.fb = -1,
                          .clip = scissor_rect,
                          .x = draw_offset.x,
                          .y = draw_offset.y,
                          .grid = GetDrawGridXScale(),
                          .v0 = pg->nv,
                          .nv = n_vertices,
                          .i0 = pg->ni,
                          .ni = n_indices};
    if (late_scale > 0) { // no canvas, no clip: drawn over the display
        b.scale = late_scale;
        b.x = late_x;
        b.y = late_y;
        b.grid = 1;
    } else if (layout.native) {
        b.fb = FindFbContaining(scissor_rect.x, scissor_rect.y);
        if (b.fb < 0 || !PrepareCanvas(&layout, b.fb)) {
            return;
        }
        b.clip = MapVramToCanvas(&layout, b.fb, scissor_rect, 1);
        b.x += canvas_shift[b.fb].x;
        b.y += canvas_shift[b.fb].y;
    }
    if (!b.scale && (b.clip.w <= 0 || b.clip.h <= 0)) {
        return;
    }
    if (pg->nb == LATE_BATCHES || pg->nv + b.nv > LATE_VERTICES ||
        pg->ni + b.ni > LATE_INDICES) {
        if (!late_full_logged) {
            late_full_logged = true;
            INFOF("late pass: more than %d batches or %d vertices, the rest "
                  "is not drawn",
                  LATE_BATCHES, LATE_VERTICES);
        }
        return;
    }
    memcpy(&pg->v[b.v0], vertex_buf, sizeof(*vertex_buf) * b.nv);
    for (int k = 0; k < b.ni; k++) {
        pg->i[b.i0 + k] = (unsigned short)(index_buf[k] + b.v0);
    }
    pg->nv += b.nv;
    pg->ni += b.ni;
    pg->b[pg->nb++] = b;
}

void Draw_Submit(void) {
#ifndef __EMSCRIPTEN__ // the browser submits at the end of the frame callback
    if (sdl3_window) {
        if (Gpu_SerialFrame()) {
            return; // the sample at present wants the whole game pass
        }
        // the game pass ends here: up to present it would count idle time.
        // GL work between here and present is in no pass.
        Gpu_Pass(-1);
        glFlush();
    }
#endif
}

void Draw_FlushBuffer(void) {
    if (n_vertices == 0) {
        return;
    }
    if (VBO == -1) {
        Draw_InitBuffer();
    }
    Cells_Set(scissor_rect);
    if (late_cur) {
        Late_Capture();
        Draw_ResetBuffer();
        return;
    }
    Late_DropShown(scissor_rect);
    hd_st.flushes++;
    pt.flushes++;
    // the area is the one of the batch: Draw_SetAreaEnd flushes before
    // updating scissor_rect
    const VideoLayout layout = ResolveVideoLayout();
    int fb_index =
        layout.native ? FindFbContaining(scissor_rect.x, scissor_rect.y) : -1;
    SDL_Rect canvas_rect = {0, 0, 0, 0};
    GLposi offset = draw_offset;
    bool keep = false;
    if (fb_index >= 0 && PrepareCanvas(&layout, fb_index)) {
        canvas_rect = MapVramToCanvas(&layout, fb_index, scissor_rect, 1);
        // the kept canvas: the framebuffer coordinates span the whole canvas
        keep = keep_batch && keep_tex;
        if (keep) {
            canvas_rect = (SDL_Rect){0, 0, canvas_size.w, canvas_size.h};
            offset.x -= fb_origins[fb_index].x + canvas_shift[fb_index].x;
            offset.y -= fb_origins[fb_index].y + canvas_shift[fb_index].y;
        }
        if (canvas_rect.w <= 0 || canvas_rect.h <= 0) {
            Draw_ResetBuffer();
            return;
        }
        offset.x += canvas_shift[fb_index].x;
        offset.y += canvas_shift[fb_index].y;
        const SDL_Rect s = ScaleRect(canvas_rect, (int)internal_res);
        glBindFramebuffer(GL_FRAMEBUFFER, canvas_fbo[fb_index]);
        glScissor(s.x, s.y, s.w, s.h);
    } else if (layout.native) {
        fb_index = -1;
        SyncDirtyCanvases(&scissor_rect);
    } else {
        LeaveNative();
    }
    const PsyzSize target_size =
        fb_index >= 0 ? canvas_size : (PsyzSize){VRAM_W, VRAM_H};
    const PsyzSize ndc_size = keep ? fb_size : target_size;

    glUseProgram(shader_program);
    glBindVertexArray(VAO);
    glBindBuffer(GL_ARRAY_BUFFER, VBO);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, EBO);
    Stream_Upload(vertex_buf, n_vertices, index_buf, n_indices);
    {
        // The grid squeezes x around the draw offset: offset + x * scale.
        // The shader does the squeeze and the viewport keeps the whole
        // target, so squeezed prims reach both edges of a wide canvas.
        const float grid_scale_x = GetDrawGridXScale();
        const float render_scale = (float)internal_res;
        glViewport(0, 0, target_size.w * (GLsizei)internal_res,
                   target_size.h * (GLsizei)internal_res);
        Uni1f(uniform_flip_y, &uni.flip, 1.0f);
        Uni2f(uniform_half_pixel, uni.half,
              keep ? 0.0f : 0.5f / (render_scale * grid_scale_x),
              keep ? 0.0f : 0.5f / render_scale);
        // a squeezed grid does not put PS1 pixels on whole target pixels
        Uni2f(uniform_sub_grid, uni.grid,
              keep || grid_scale_x != 1.0f ? 1.0f : render_scale,
              keep ? 1.0f : render_scale);
        Uni2f(uniform_draw_offset, uni.offset, (float)offset.x / grid_scale_x,
              (float)offset.y);
        Uni2f(uniform_target_size, uni.target,
              (float)ndc_size.w / grid_scale_x, (float)ndc_size.h);
        if (hd_over_count && fb_index >= 0) {
            Hd_OverDropShown(fb_index);
        }
        if (hd_cur && hd_cur->over && fb_index >= 0 && !keep &&
            hd_over_count == HD_OVER_MAX && !hd_over_full_logged) {
            hd_over_full_logged = true;
            INFOF("HD over: more than %d HD primitives in a frame, the rest "
                  "stay at the canvas resolution",
                  HD_OVER_MAX);
        }
        if (hd_cur && hd_cur->over && fb_index >= 0 && !keep &&
            n_vertices <= 4 && n_indices <= 6 &&
            hd_over_count < HD_OVER_MAX) {
            struct HdOver* o = &hd_over[hd_over_count++];
            hd_live.stale = true;
            memcpy(o->v, vertex_buf, sizeof(*vertex_buf) * n_vertices);
            memcpy(o->idx, index_buf, sizeof(*index_buf) * n_indices);
            o->ni = n_indices;
            o->fb = fb_index;
            o->shown = false;
            o->x0 = o->x1 = vertex_buf[0].x;
            o->y0 = o->y1 = vertex_buf[0].y;
            for (int i = 1; i < n_vertices; i++) {
                o->x0 = MIN(o->x0, vertex_buf[i].x);
                o->x1 = MAX(o->x1, vertex_buf[i].x);
                o->y0 = MIN(o->y0, vertex_buf[i].y);
                o->y1 = MAX(o->y1, vertex_buf[i].y);
            }
            o->x0 += draw_offset.x;
            o->x1 += draw_offset.x;
            o->y0 += draw_offset.y;
            o->y1 += draw_offset.y;
            o->offset[0] = (float)offset.x / grid_scale_x;
            o->offset[1] = (float)offset.y;
            o->half[0] = 0.5f / (render_scale * grid_scale_x);
            o->half[1] = 0.5f / render_scale;
            o->target[0] = (float)ndc_size.w / grid_scale_x;
            o->target[1] = (float)ndc_size.h;
            o->hd = *hd_cur;
            o->hidden = false;
            o->add = Hd_OverAdditive(&vertex_buf[0]);
            o->shade = Fx_Active();
            o->sub[0] = grid_scale_x != 1.0f ? 1.0f : render_scale;
            o->sub[1] = render_scale;
            o->clip = canvas_rect;
            if (o->add || o->shade) {
                n_indices = 0;
            }
        }
    }
    UniHdOn(keep ? 2 : hd_cur != NULL);
    if (keep) {
        const float map[4] = {(float)hd_keep.x, (float)hd_keep.y,
                              (float)hd_keep.w, (float)hd_keep.h};
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, keep_tex);
        glActiveTexture(GL_TEXTURE0);
        Uni4fv(uniform_hd_map, uni.map, map);
    } else if (hd_cur) {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, hd_cur->tex);
        const GLint wrap = hd_cur->clamp[0] < 0 ? GL_REPEAT : GL_CLAMP_TO_EDGE;
        if (hd_cur->file >= 0 && hd_files[hd_cur->file].wrap != wrap) {
            hd_files[hd_cur->file].wrap = wrap;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
        }
        glActiveTexture(GL_TEXTURE0);
        Uni4fv(uniform_hd_map, uni.map, hd_cur->map);
        Uni4fv(uniform_hd_clamp, uni.clamp, hd_cur->clamp);
        // a screen shader draws HD art at 1x: half a mip level keeps thin lines
        Uni1f(uniform_hd_bias, &uni.bias, Fx_Active() ? -0.5f : 0.0f);
    }
    DrawRuns(vertex_buf, index_buf, n_indices, fb_index < 0);
    if (fb_index >= 0) {
        if (keep) {
            Cells_Set(GetFbRect(fb_index));
        }
        InvalidateCanvas(
            &layout, fb_index, keep ? GetFbRect(fb_index) : scissor_rect);
        RestoreDrawTarget();
    } else {
        // a draw into VRAM: an HD rect under it no longer holds its upload
        Hd_Mark(scissor_rect.x, scissor_rect.y, scissor_rect.w, scissor_rect.h,
                true);
        SyncScaledVramToNative();
        if (!HasSeparateDrawTarget()) {
            MarkRgb24Dirty(
                scissor_rect.x, scissor_rect.y, scissor_rect.w, scissor_rect.h);
        }
    }
    Draw_ResetBuffer();
}

// the textures and uniforms of one hd_over entry, the program bound
static void Hd_OverState(const struct HdOver* o, float bias) {
    Uni2f(uniform_draw_offset, uni.offset, o->offset[0], o->offset[1]);
    Uni2f(uniform_half_pixel, uni.half, o->half[0], o->half[1]);
    Uni2f(uniform_target_size, uni.target, o->target[0], o->target[1]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, o->hd.tex);
    glActiveTexture(GL_TEXTURE0);
    Uni4fv(uniform_hd_map, uni.map, o->hd.map);
    Uni4fv(uniform_hd_clamp, uni.clamp, o->hd.clamp);
    Uni1f(uniform_hd_bias, &uni.bias, bias);
}

static void Hd_OverBind(float flip) {
    glUseProgram(shader_program);
    glBindVertexArray(VAO);
    glBindBuffer(GL_ARRAY_BUFFER, VBO);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, EBO);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, vram_texture);
    Uni1f(uniform_flip_y, &uni.flip, flip);
    UniHdOn(1);
    SetBlendMode(BLEND_ADD);
}

// an entry that a primitive is about to cover: into its canvas now, as HD
// goes under a screen shader. The batch still collected cannot overlap it.
static void Hd_OverToCanvas(const struct HdOver* o) {
    const VideoLayout layout = ResolveVideoLayout();
    if (!PrepareCanvas(&layout, o->fb)) {
        return;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, canvas_fbo[o->fb]);
    glViewport(0, 0, canvas_size.w * (GLsizei)internal_res,
               canvas_size.h * (GLsizei)internal_res);
    const SDL_Rect s = ScaleRect(o->clip, (int)internal_res);
    glScissor(s.x, s.y, s.w, s.h);
    Hd_OverBind(1.0f);
    Uni2f(uniform_sub_grid, uni.grid, o->sub[0], o->sub[1]);
    Hd_OverState(o, -0.5f);
    Stream_Upload(o->v, 4, o->idx, o->ni);
    DrawIndices(0, o->ni);
    InvalidateCanvas(&layout, o->fb,
                     (SDL_Rect){o->x0, o->y0, o->x1 - o->x0, o->y1 - o->y0});
    RestoreDrawTarget();
}

// the canvas fb is about to be copied (a melt): its pictures go into it first
static void Hd_OverKeep(int fb) {
    for (int i = 0; i < hd_over_count; i++) {
        struct HdOver* o = &hd_over[i];
        if (o->fb == fb && o->shade && !o->hidden) {
            Hd_OverToCanvas(o);
            o->hidden = true;
        }
    }
}

// An entry that the present of framebuffer fb does not draw. One from before
// the shader came on has its copy in the canvas, so in the shader picture.
static bool Hd_OverSkip(const struct HdOver* o, int fb) {
    return o->fb != fb || o->hidden || (!o->shade && Fx_Active());
}

// the hd_over primitives of the presented framebuffer, into the viewport d of
// fbo (row 0 is at the bottom: y flips)
static void Hd_DrawOver(int fb, GLuint fbo, SDL_Rect d) {
    if (VBO == -1) {
        return;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(d.x, d.y, d.w, d.h);
    Hd_OverBind(-1.0f);
    Uni2f(uniform_sub_grid, uni.grid, 1.0f, 1.0f); // window pixels: no PS1 grid
    // one upload for all the entries, then only draws
    static Vertex v[HD_OVER_MAX * 4];
    static unsigned short idx[HD_OVER_MAX * 6];
    int nv = 0, ni = 0;
    for (int i = 0; i < hd_over_count; i++) {
        struct HdOver* o = &hd_over[i];
        if (o->fb != fb) {
            continue;
        }
        o->shown = true;
        hd_live.stale = true;
        if (Hd_OverSkip(o, fb)) {
            continue;
        }
        memcpy(&v[nv], o->v, sizeof(o->v));
        for (int k = 0; k < o->ni; k++) {
            idx[ni + k] = (unsigned short)(o->idx[k] + nv);
        }
        nv += 4;
        ni += o->ni;
    }
    if (ni) {
        Stream_Upload(v, nv, idx, ni);
    }
    for (int i = 0, first = 0; i < hd_over_count; i++) {
        struct HdOver* o = &hd_over[i];
        if (Hd_OverSkip(o, fb)) {
            continue;
        }
        Hd_OverState(o, 0.0f);
        DrawIndices(first, first + o->ni);
        first += o->ni;
    }
}

// the list over a screen shader picture at the window rect d. A bent shader:
// flat into a picture of the output size, then one pass that bends it
static void Hd_OverAfterFx(int fb, SDL_Rect d) {
    const int i = Psyz_Shader - 1;
    if (i >= FX_COUNT || !screen_shaders[i].warp || Psyz_ShaderCurve <= 0 ||
        fx[i].plain) {
        Hd_DrawOver(fb, 0, d);
        return;
    }
    // the box of the entries, in picture pixels from the top left
    float x0 = (float)d.w, y0 = (float)d.h, x1 = 0, y1 = 0;
    for (int n = 0; n < hd_over_count; n++) {
        struct HdOver* o = &hd_over[n];
        if (o->fb == fb) {
            o->shown = true;
        }
        if (Hd_OverSkip(o, fb)) {
            continue;
        }
        // one canvas pixel around: polygons move by half of one
        const float px = (float)d.w / o->target[0];
        const float py = (float)d.h / o->target[1];
        for (int k = 0; k < 4; k++) {
            if (k == 3 && o->ni < 6) {
                break;
            }
            const float x = ((float)o->v[k].x + o->offset[0]) * px;
            const float y = ((float)o->v[k].y + o->offset[1]) * py;
            x0 = SDL_min(x0, x - px);
            y0 = SDL_min(y0, y - py);
            x1 = SDL_max(x1, x + px);
            y1 = SDL_max(y1, y + py);
        }
    }
    const int bx0 = SDL_max((int)x0, 0), by0 = SDL_max((int)y0, 0);
    const int bx1 = SDL_min((int)x1 + 1, d.w), by1 = SDL_min((int)y1 + 1, d.h);
    if (bx0 >= bx1 || by0 >= by1) {
        return;
    }
    Fx_BendLink();
    glActiveTexture(GL_TEXTURE0);
    if (!fx_bend.program ||
        !Fx_Image(&fx_over_img, GL_RGBA8, d.w, d.h)) {
        Hd_DrawOver(fb, 0, d);
        return;
    }
    if (fx_over_img.filter != GL_LINEAR) {
        fx_over_img.filter = GL_LINEAR;
        glBindTexture(GL_TEXTURE_2D, fx_over_img.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fx_over_img.fbo);
    glEnable(GL_SCISSOR_TEST);
    glScissor(bx0, d.h - by1, bx1 - bx0, by1 - by0);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(0, 0, 0, 1);
    Hd_DrawOver(fb, fx_over_img.fbo, (SDL_Rect){0, 0, d.w, d.h});

    // the bend moves a point by less than 3% of the picture at curve 1
    const int mx = d.w * Psyz_ShaderCurve * 3 / 10000 + 2;
    const int my = d.h * Psyz_ShaderCurve * 3 / 10000 + 2;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(d.x, d.y, d.w, d.h);
    glScissor(d.x + SDL_max(bx0 - mx, 0), d.y + d.h - SDL_min(by1 + my, d.h),
              SDL_min(bx1 + mx, d.w) - SDL_max(bx0 - mx, 0),
              SDL_min(by1 + my, d.h) - SDL_max(by0 - my, 0));
    glUseProgram(fx_bend.program);
    glUniform2f(fx_bend.origin, (float)d.x, (float)d.y);
    // half a texel inside: the filter reads nothing that was not cleared
    glUniform4f(fx_bend.box, (bx0 + 0.5f) / d.w, (by0 + 0.5f) / d.h,
                (bx1 - 0.5f) / d.w, (by1 - 0.5f) / d.h);
    glBindVertexArray(fx_vao);
    glBindTexture(GL_TEXTURE_2D, fx_over_img.tex);
    glDrawArrays(GL_TRIANGLES, 0, 3); // fx_warp is still on its unit
    const SDL_Rect s = ScaleRect(scissor_rect, (int)internal_res);
    glScissor(s.x, s.y, s.w, s.h); // the box of the game, for the next frame
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(VAO);
    glUseProgram(shader_program);
    glBindTexture(GL_TEXTURE_2D, vram_texture);
}

// src describes the display for screen batches, otherwise the canvas or VRAM.
static void Late_Draw(int fb, SDL_Rect vp, SDL_Rect src, bool screen) {
    if (VBO == -1 || src.w <= 0 || src.h <= 0 || vp.w <= 0 || vp.h <= 0) {
        return;
    }
    GLint box[4];
    glGetIntegerv(GL_SCISSOR_BOX, box);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(vp.x, vp.y, vp.w, vp.h);
    glUseProgram(shader_program);
    glBindVertexArray(VAO);
    glBindBuffer(GL_ARRAY_BUFFER, VBO);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, EBO);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, vram_texture);
    Uni1f(uniform_flip_y, &uni.flip, -1.0f);
    Uni2f(uniform_sub_grid, uni.grid, 1.0f, 1.0f); // window pixels: no PS1 grid
    UniHdOn(0);
    glEnable(GL_SCISSOR_TEST);
    const float sx = (float)vp.w / (float)src.w;
    const float sy = (float)vp.h / (float)src.h;
    for (int k = 0; k < LATE_PAGES; k++) {
        struct LatePage* pg = &late_pages[k];
        if (screen ? pg != late_screen
                   : fb < 0 && !SDL_HasRectIntersection(&pg->area, &src)) {
            continue;
        }
        bool uploaded = false; // the whole page, at its first drawn batch
        for (int j = 0; j < pg->nb; j++) {
            const struct LateBatch* b = &pg->b[j];
            if ((b->scale > 0) != screen || (!screen && b->fb != fb)) {
                continue;
            }
            pg->shown = true;
            if (under_covered && !screen) {
                continue;
            }
            if (b->scale > 0) { // units of scale display pixels
                const float s = (float)b->scale;
                glScissor(vp.x, vp.y, vp.w, vp.h);
                Uni2f(uniform_draw_offset, uni.offset, b->x / s, b->y / s);
                Uni2f(uniform_half_pixel, uni.half, 0, 0);
                Uni2f(uniform_target_size, uni.target, src.w / s, src.h / s);
            } else {
                // the clip in window pixels; window row 0 is at the bottom
                const int x0 = vp.x + SDL_lroundf((b->clip.x - src.x) * sx);
                const int x1 =
                    vp.x + SDL_lroundf((b->clip.x + b->clip.w - src.x) * sx);
                const int y0 =
                    vp.y + vp.h -
                    SDL_lroundf((b->clip.y + b->clip.h - src.y) * sy);
                const int y1 =
                    vp.y + vp.h - SDL_lroundf((b->clip.y - src.y) * sy);
                if (x1 <= x0 || y1 <= y0) {
                    continue;
                }
                glViewport(vp.x, vp.y, vp.w, vp.h);
                glScissor(x0, y0, x1 - x0, y1 - y0);
                Uni2f(uniform_draw_offset, uni.offset,
                      (float)(b->x - src.x) / b->grid, (float)(b->y - src.y));
                Uni2f(uniform_half_pixel, uni.half,
                      0.5f / ((float)internal_res * b->grid),
                      0.5f / (float)internal_res);
                Uni2f(uniform_target_size, uni.target, (float)src.w / b->grid,
                      (float)src.h);
            }
            if (!uploaded) {
                Stream_Upload(pg->v, pg->nv, pg->i, pg->ni);
                uploaded = true;
            }
            const int first = stream_first;
            stream_first += b->i0;
            DrawRuns(pg->v, &pg->i[b->i0], b->ni, false);
            stream_first = first;
        }
    }
    glViewport(vp.x, vp.y, vp.w, vp.h);
    glDisable(GL_SCISSOR_TEST);
    glScissor(box[0], box[1], box[2], box[3]);
}

static void Late_DrawScreen(int win_w, int win_h) {
    if (!late_screen || !late_screen->nb) {
        return;
    }
    const PsyzSize disp = Sdl3Common_DisplaySize();
    SDL_Rect vp = {0, 0, win_w, win_h};
    if (simulated_display.w > 0 && simulated_display.h > 0) {
        PsyzRect fit = VideoLayout_Present(
            (PsyzSize){win_w, win_h}, simulated_display, simulated_display);
        vp = (SDL_Rect){fit.sx, win_h - fit.ey, fit.ex - fit.sx, fit.ey - fit.sy};
    }
    Late_Draw(-1, vp, (SDL_Rect){0, 0, disp.w, disp.h}, true);
}

int Psyz_VideoSetLate(int on) {
    if (!sdl3_window) {
        return 0;
    }
    // a 64-bit target queues DrawOTag until DrawSync: the work queued
    // before the switch is drawn before it
    Psyz_GpuExeque();
    late_cur = NULL;
    late_scale = 0;
    if (!on) {
        return 1;
    }
    // the page of this draw area, else a free one, else a shown one
    struct LatePage* pg = NULL;
    for (int k = 0; !pg && k < LATE_PAGES; k++) {
        if (SDL_HasRectIntersection(&late_pages[k].area, &scissor_rect)) {
            pg = &late_pages[k];
        }
    }
    for (int k = 0; !pg && k < LATE_PAGES; k++) {
        if (!late_pages[k].nb || late_pages[k].shown) {
            pg = &late_pages[k];
        }
    }
    if (!pg) {
        pg = &late_pages[0];
    }
    Late_Reset(pg);
    pg->area = scissor_rect;
    late_cur = pg;
    return 1;
}

int Psyz_VideoSetLateScreen(int scale, int x, int y) {
    if (!late_cur) {
        return 0;
    }
    Psyz_GpuExeque(); // the batches before keep their own space
    late_scale = scale > 0 ? scale : 0;
    if (late_scale) {
        late_screen = late_cur;
    }
    late_x = x;
    late_y = y;
    return 1;
}
