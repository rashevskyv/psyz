// Psyz_HdTexAfterShader: an HD picture drawn after a screen shader
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psyz.h>
#include <psyz/video.h>
#include <libetc.h>
#include <libgpu.h>
#include "ztest.h"

// the desktop GL backend only: no HD pictures or shaders on PS1 and PSP
#if defined(__psyz) && (defined(__linux__) || defined(_WIN32))

enum { TW = 64, TH = 32, HDW = TW * 4, HDH = TH * 4, X = 40, Y = 30 };
enum { BLOCKS = HDW / 4 * HDH / 4, BG = 0x3000, SCANLINES = 1, GEOM = 5 };

// Psyz_VideoAllocCapturedFrame gives the canvas, without what is drawn after
// the shader: read the front buffer of the window through SDL and GL
extern void* SDL_GL_GetCurrentWindow(void);
extern bool SDL_SetWindowSize(void* window, int w, int h);
extern bool SDL_SyncWindow(void* window);
extern bool SDL_GetWindowSizeInPixels(void* window, int* w, int* h);
extern void (*SDL_GL_GetProcAddress(const char* name))(void);

static unsigned char* Window(int* w, int* h) {
    void (*get)(unsigned, int*) =
        (void (*)(unsigned, int*))SDL_GL_GetProcAddress("glGetIntegerv");
    void (*bind)(unsigned, unsigned) =
        (void (*)(unsigned, unsigned))SDL_GL_GetProcAddress(
            "glBindFramebuffer");
    void (*buffer)(unsigned) =
        (void (*)(unsigned))SDL_GL_GetProcAddress("glReadBuffer");
    void (*store)(unsigned, int) =
        (void (*)(unsigned, int))SDL_GL_GetProcAddress("glPixelStorei");
    void (*read)(int, int, int, int, unsigned, unsigned, void*) =
        (void (*)(int, int, int, int, unsigned, unsigned,
                  void*))SDL_GL_GetProcAddress("glReadPixels");
    int old, align;
    SDL_GetWindowSizeInPixels(SDL_GL_GetCurrentWindow(), w, h);
    unsigned char* img = malloc((size_t)*w * *h * 3);
    get(0x8CAA, &old);   // GL_READ_FRAMEBUFFER_BINDING
    get(0x0D05, &align); // GL_PACK_ALIGNMENT
    bind(0x8CA8, 0);     // GL_READ_FRAMEBUFFER
    buffer(0x0404);      // GL_FRONT
    store(0x0D05, 1);
    read(0, 0, *w, *h, 0x1907, 0x1401, img); // GL_RGB, GL_UNSIGNED_BYTE
    buffer(0x0405);                          // GL_BACK
    bind(0x8CA8, (unsigned)old);
    store(0x0D05, align);
    return img;
}

static u8 hdt[28 + BLOCKS * 8];
static const char* const listed[] = {"hdover_"};

typedef struct {
    DRAWENV draw;
    DISPENV disp;
    OT_TYPE ot[2];
    SPRT sprt;
    DR_MODE mode;
    TILE tile;
} Frame;
static Frame f;

// a BC1 .hdt of vertical stripes, red and green, half a game pixel wide
static void AddPicture(void) {
    static u_short px[TW * TH];
    static char name[64];
    const u32 head[2] = {1, 0};
    const u16 dim[4] = {HDW, HDH, 1, 0};
    const u32 size[2] = {BLOCKS * 8, BLOCKS * 8};
    memcpy(hdt, "PSYZHDT1", 8);
    memcpy(hdt + 8, head, 4);
    memcpy(hdt + 12, dim, 8);
    memcpy(hdt + 20, size, 8);
    for (int i = 0; i < BLOCKS; i++) {
        const u8 block[8] = {0x00, 0xF8, 0xE0, 0x07, 0x50, 0x50, 0x50, 0x50};
        memcpy(hdt + 28 + i * 8, block, 8);
    }
    for (int i = 0; i < TW * TH; i++) {
        px[i] = 0x7FFF;
    }
    u32 hash = 0x811C9DC5;
    for (int i = 0; i < TW * TH * 2; i++) {
        hash = (hash ^ ((const u8*)px)[i]) * 0x01000193;
    }
    snprintf(name, sizeof(name), "hdover_t__512_0_%dx%d_16_%08x.hdt", TW, TH,
             hash);
    static PsyzHdMemFile file;
    file = (PsyzHdMemFile){.name = name, .data = hdt, .size = sizeof(hdt)};
    static int added;
    if (!added) {
        added = Psyz_HdTexAddMem("test", &file, 1);
    }
    RECT r = {512, 0, TW, TH};
    LoadImage(&r, (u_long*)px);
    DrawSync(0);
}

ZTEST_SETUP(hdover) {
    RECT vram = {0, 0, 1024, 512};
    Psyz_VideoSetDitheringMode(PSYZ_DITHER_OFF);
    Psyz_VideoSetInternalResolution(1);
    ResetGraph(0);
    SetDefDrawEnv(&f.draw, 0, 0, 320, 240);
    SetDefDispEnv(&f.disp, 0, 0, 320, 240);
    f.draw.dtd = 0;
    f.draw.isbg = 1;
    setRGB0(&f.draw, 0, 0, 96);
    ClearImage(&vram, 0, 0, 0);
    DrawSync(0);
    PutDispEnv(&f.disp);
    SetDispMask(1);
    zassert_s32_eq(0, Psyz_VideoSetResolution((PsyzSize){426, 240}));
    AddPicture();
    Psyz_HdTexAfterShader(listed, 1);
}

ZTEST_TEARDOWN(hdover) {
    Psyz_Shader = 0;
    Psyz_HdTexEnable(1);
    Psyz_HdTexAfterShader(NULL, 0);
    Psyz_VideoSetScale(0);
    Psyz_VideoSetAspectMode(PSYZ_ASPECT_DISPLAY);
    Psyz_VideoSetLinearPresent(0);
    Psyz_VideoSetInternalResolution(1);
    Psyz_VideoSetResolution(PSYZ_DEFAULT_RESOLUTION);
    SDL_SetWindowSize(SDL_GL_GetCurrentWindow(), 1280, 720);
    SDL_SyncWindow(SDL_GL_GetCurrentWindow());
    ResetGraph(0);
}

enum { WHITE_TILE, PICTURE, COVERED, ADDITIVE };

// draws the frame a few times (the first one builds the shader) and reads the window
static unsigned char* Draw(int what, int* w, int* h) {
    for (int i = 0; i < 3; i++) {
        // 4 window pixels for each canvas pixel
        if (i == 1) {
            SDL_SetWindowSize(SDL_GL_GetCurrentWindow(), 1920, 1080);
            SDL_SyncWindow(SDL_GL_GetCurrentWindow());
        }
        ClearOTag(f.ot, 2);
        SetSprt(&f.sprt);
        setXY0(&f.sprt, X, Y);
        setWH(&f.sprt, TW, TH);
        setUV0(&f.sprt, 0, 0);
        setRGB0(&f.sprt, 128, 128, 128);
        setSemiTrans(&f.sprt, what == ADDITIVE);
        SetDrawMode(
            &f.mode, 0, 0, getTPage(2, what == ADDITIVE, 512, 0), NULL);
        SetTile(&f.tile);
        if (what == WHITE_TILE) {
            setXY0(&f.tile, X, Y);
            setWH(&f.tile, TW, TH);
            setRGB0(&f.tile, 255, 255, 255);
            addPrim(f.ot, &f.tile);
        } else {
            if (what == COVERED) { // the right half; added first, drawn last
                setXY0(&f.tile, X + TW / 2, Y);
                setWH(&f.tile, TW / 2, TH);
                setRGB0(&f.tile, 255, 255, 0);
                addPrim(f.ot, &f.tile);
            }
            addPrim(f.ot, &f.sprt);
            addPrim(f.ot, &f.mode);
        }
        PutDrawEnv(&f.draw);
        DrawOTag(f.ot);
        DrawSync(0);
        VSync(0);
        PutDispEnv(&f.disp);
    }
    return Window(w, h);
}

// 1 red, 2 green: the pure colours of the HD picture, which a shader dims
static int Pure(const unsigned char* p) {
    if (p[0] > 200 && p[1] < 60 && p[2] < 60) {
        return 1;
    }
    return p[1] > 200 && p[0] < 60 && p[2] < 60 ? 2 : 0;
}

static int White(const unsigned char* p) {
    return p[0] > 60 && p[1] > 60 && p[2] > 60;
}

static void Box(const unsigned char* img, int w, int h,
                int (*in)(const unsigned char*), int box[4]) {
    box[0] = w, box[1] = h, box[2] = box[3] = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (in(img + (y * w + x) * 3)) {
                box[0] = x < box[0] ? x : box[0];
                box[1] = y < box[1] ? y : box[1];
                box[2] = x > box[2] ? x : box[2];
                box[3] = y > box[3] ? y : box[3];
            }
        }
    }
}

// changes between red and green along the middle row of the box
static int Stripes(const unsigned char* img, int w, const int box[4]) {
    int n = 0, last = 0;
    for (int x = box[0]; x <= box[2]; x++) {
        const int c = Pure(img + ((box[1] + box[3]) / 2 * w + x) * 3);
        n += c && last && c != last;
        last = c ? c : last;
    }
    return n;
}

static u_short Canvas(int x, int y) {
    static u_short px[2];
    RECT r = {(short)x, (short)y, 2, 1};
    StoreImage(&r, (u_long*)px);
    DrawSync(0);
    return px[0] & 0x7FFF;
}

// the display of the file select in 16:9, as wide.c sets it: a 384 wide TV
// frame with non-square pixels, at internal resolution 4
static void FileSelect(void) {
    Psyz_VideoSetAspectMode(PSYZ_ASPECT_DISPLAY);
    Psyz_VideoSetLinearPresent(1);
    Psyz_VideoSetInternalResolution(4);
    Psyz_VideoSetScale(4);
    Psyz_VideoSetResolution((PsyzSize){1920, 960});
    SetDefDrawEnv(&f.draw, 0, 0, 384, 240);
    SetDefDispEnv(&f.disp, 0, 0, 384, 240);
    f.draw.dtd = 0;
    f.draw.isbg = 1;
    setRGB0(&f.draw, 0, 0, 96);
    PutDispEnv(&f.disp);
}

// the HD colours at the window resolution, where the shader puts the same
// rectangle of the canvas; the canvas has no copy
ZTEST(hdover, drawn_after_the_shader) {
    static const int shaders[] = {SCANLINES, GEOM};
    for (int s = 0; s < 4; s++) {
        if (s == 2) {
            FileSelect();
        }
        int w, h, ref[4], got[4];
        Psyz_Shader = shaders[s % 2];
        zexpect_s32_eq(1, Psyz_HdTexAfterShaderOn());
        unsigned char* img = Draw(WHITE_TILE, &w, &h);
        Box(img, w, h, White, ref);
        free(img);
        img = Draw(PICTURE, &w, &h);
        Box(img, w, h, Pure, got);
        zprintf("  shader %d, window %dx%d: canvas rect %d,%d-%d,%d, HD "
                "%d,%d-%d,%d, %d stripes\n",
                shaders[s % 2], w, h, ref[0], ref[1], ref[2], ref[3], got[0],
                got[1], got[2], got[3], Stripes(img, w, got));
        for (int i = 0; i < 4; i++) {
            zexpect_s32_le(4, abs(got[i] - ref[i]));
        }
        // 2 per game pixel; a 1x canvas holds 1 at most. The file select has
        // only 1.7 window pixels for a stripe, the bend blurs some of them
        zexpect_s32_ge(s < 2 ? TW * 3 / 2 : TW + 1, Stripes(img, w, got));
        free(img);
        zexpect_s32_eq(BG, Canvas(X + TW / 4, Y + TH / 2));
        zexpect_s32_eq(BG, Canvas(X + TW * 3 / 4, Y + TH / 2));
    }
}

// a covering primitive: the picture goes into the canvas, below the cover
static void Covered(void) {
    int w, h, box[4];
    Psyz_Shader = GEOM;
    unsigned char* img = Draw(COVERED, &w, &h);
    Box(img, w, h, Pure, box);
    zexpect_s32_le(TW, Stripes(img, w, box));
    free(img);
    zexpect_s32_ne(BG, Canvas(X + TW / 4, Y + TH / 2));
    zexpect_s32_eq(0x03FF, Canvas(X + TW * 3 / 4, Y + TH / 2));
}

ZTEST(hdover, covered_goes_to_the_canvas) { Covered(); }

ZTEST(hdover, covered_in_the_file_select) {
    FileSelect();
    Covered();
}

ZTEST(hdover, no_change_without_a_shader) {
    int w, h, w2, h2;
    Psyz_Shader = 0;
    unsigned char* a = Draw(PICTURE, &w, &h);
    Psyz_HdTexAfterShader(NULL, 0);
    unsigned char* b = Draw(PICTURE, &w2, &h2);
    zassert_s32_eq(w, w2);
    zassert_s32_eq(h, h2);
    zexpect_s32_eq(0, memcmp(a, b, (size_t)w * h * 3));
    free(a);
    free(b);
}

// a melt copies the frame: the picture is in the copy
ZTEST(hdover, copied_with_the_frame) {
    RECT frame = {0, 0, 320, 240};
    int w, h;
    Psyz_Shader = GEOM;
    free(Draw(PICTURE, &w, &h));
    MoveImage(&frame, 0, 256);
    DrawSync(0);
    zexpect_s32_ne(BG, Canvas(X + TW / 4, 256 + Y + TH / 2));
}

// pixels written over its right half: the left half stays, in the canvas
ZTEST(hdover, overwritten_with_the_frame) {
    static u_short black[TW / 2 * TH];
    RECT right = {X + TW / 2, Y, TW / 2, TH}, empty = {512, 256, TW / 2, TH};
    Psyz_Shader = GEOM;
    for (int write = 0; write < 3; write++) {
        int w, h, box[4];
        free(Draw(PICTURE, &w, &h));
        if (write == 0) {
            ClearImage(&right, 0, 0, 0);
        } else if (write == 1) {
            MoveImage(&empty, right.x, right.y);
        } else {
            LoadImage(&right, (u_long*)black);
        }
        DrawSync(0);
        VSync(0);
        unsigned char* img = Window(&w, &h);
        Box(img, w, h, Pure, box);
        zexpect_s32_le(TW, Stripes(img, w, box));
        free(img);
        zexpect_s32_ne(BG, Canvas(X + TW / 4, Y + TH / 2));
        zexpect_s32_eq(0, Canvas(X + TW * 3 / 4, Y + TH / 2));
    }
}

static void CastlePlay(void) {
    static int allowed;
    if (!allowed) {
        allowed = Psyz_HdTexAllow(512, 0, TW, TH, 16);
    }
    Psyz_HdTexEnable(2);
}

// The shader comes on over a held frame. Its canvas has the picture already,
// but not an additive one.
ZTEST(hdover, drawn_once_in_a_held_frame) {
    CastlePlay();
    setRGB0(&f.draw, 0, 0, 0); // the additive colours stay pure
    for (int what = PICTURE; what <= ADDITIVE; what += ADDITIVE - PICTURE) {
        int w, h, box[4];
        Psyz_Shader = 0;
        free(Draw(what, &w, &h));
        Psyz_Shader = GEOM;
        VSync(0);
        VSync(0);
        unsigned char* img = Window(&w, &h);
        Box(img, w, h, Pure, box);
        const int n = Stripes(img, w, box);
        zexpect_s32_eq(what == ADDITIVE, n > TW);
        free(img);
    }
}

// castle play (mode 2): the over list with a shader off and on
ZTEST(hdover, castle_play) {
    CastlePlay();
    for (int shader = 0; shader <= GEOM; shader += GEOM) {
        int w, h, box[4];
        Psyz_Shader = shader;
        unsigned char* img = Draw(PICTURE, &w, &h);
        Box(img, w, h, Pure, box);
        zexpect_s32_ge(TW * 3 / 2, Stripes(img, w, box));
        free(img);
        // without a shader the canvas keeps its own copy, with one it has none
        zexpect_s32_eq(shader != 0, Canvas(X + TW / 4, Y + TH / 2) == BG);
    }
}
#endif
