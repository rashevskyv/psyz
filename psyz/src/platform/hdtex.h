#ifndef HDTEX_H
#define HDTEX_H

// HD texture replacement: loose PNG files that replace a VRAM rectangle.
// File name: <free text>__<x>_<y>_<w>x<h>_<bpp>_<hash8>[_c<clut8>].png
// or .hdt: the same picture as BC1/BC3 blocks with mips (tools/hdtex_pack.py);
// a .hdt wins over a .png of the same key in its folder, the .png stays the
// fallback when the GPU has no S3TC
// x y w h are VRAM halfwords, bpp is 4, 8 or 16, hash is the FNV-1a 32 of
// the rect rows, clut the FNV-1a of the 16 or 256 CLUT words (none: any).
// The whole PNG maps to the whole rect. A primitive that samples inside an
// indexed rect while the rect holds that content draws the PNG instead.
// A free text that ends in "_169" marks a file for a wide (16:9) canvas: it
// wins there over the plain file of the same key and is never used elsewhere.

#include <dirent.h>
#include <stdio.h>
#include <string.h>

#define HD_MAX_RECTS 64
#define HD_MAX_LOGGED 256
// RGBA bytes with mipmaps. 64 MB was too small for the name entry screen
// (the owner pack alone needs 78 MB, the 96 glow states of the HD square
// 33 MB more): every glow state was decoded again on every cycle
#define HD_BUDGET ((size_t)128 << 20)
#define HD_MAX_SIZE 2048
#define HD_HOT 120   // frames after a draw in which no eviction takes it
#define HD_IDLE 1800 // frames without a draw: a play picture is released
#define HD_UPLOAD_MS 4.0 // uploads of the async loads in one frame, at most

typedef struct {
    int x, y, w, h, bpp;
    u32 hash;
    bool dirty;    // an upload touched it: hash again at the next sample
    bool poisoned; // a draw wrote into it: no HD until the next upload
    bool play;     // Psyz_HdTexAddPlayDir: matches in play, in the canvas
} HdRect;

// a decoded picture: RGBA8 (a PNG, level 0) or the BC1/BC3 levels of a .hdt
typedef struct {
    int fmt; // 0 RGBA8 in s, 1 BC1, 3 BC3 in data
    int w, h, levels;
    size_t size;
    SDL_Surface* s;
    u8* data;
} HdImage;

typedef struct {
    int rect, dir;
    u32 hash, clut;
    bool has_clut, failed, wide, packed;
    bool hidden; // Psyz_HdTexHide
    bool after;  // Psyz_HdTexAfterShader
    char* path;
    const u8* mem; // the file bytes when linked in (Psyz_HdTexAddMem)
    size_t msize;
    GLuint tex;
    GLint wrap; // the wrap mode tex has now
    int tw, th;
    size_t bytes;
    unsigned last_use, retry; // retry: no load before this frame
    SDL_AtomicInt decoding; // 1: on the thread, 2: done in decoded
    SDL_Thread* thread;     // to join, see Hd_WaitDecoders
    HdImage* decoded;
} HdFile;

typedef struct {
    GLuint tex;
    float map[4];   // rect origin and size in texels, relative to the page
    float clamp[4]; // primitive UV box in PNG coordinates; x < 0: repeat
    int file;       // of tex in hd_files, which may move
    bool over;      // mode 2: drawn again over the canvas at present
} HdDraw;
static bool hd_add_play;

static u16 hd_shadow[VRAM_W * VRAM_H]; // CPU copy of VRAM, kept from boot
static HdRect hd_rects[HD_MAX_RECTS];
static int hd_rect_count;
// the rects that touch each 64x256 VRAM cell, one bit per rect, per depth:
// Hd_MatchPrim then tests only the rects of its cell, not all of them
_Static_assert(HD_MAX_RECTS <= 64, "one bit per rect");
static uint64_t hd_cells[3][2][16];
#define HD_CELL_X(x) MIN((x) / 64, 15)
#define HD_CELL_Y(y) MIN((y) / 256, 1)
static HdFile* hd_files;
static int hd_count, hd_cap;
static HdDraw hd_draw;
static const HdDraw* hd_cur; // the HD primitive of the next flush
static int hd_recent;        // frames left in which HD forces AUTO resolution
static bool hd_res_failed;
static int hd_on = 1; // Psyz_HdTexEnable: 0 off, 1 all, 2 Psyz_HdTexAllow only
#define HD_MAX_ALLOW 16
#define HD_ALLOW_KEEP 600 // frames the allow-listed PNGs stay after the last use
static struct {
    int x, y, w, h, bpp;
} hd_allow[HD_MAX_ALLOW];
static int hd_allow_count;
static unsigned hd_frame = 16;
static size_t hd_bytes;
static struct {
    int rect;
    u32 hash, clut;
} hd_logged[HD_MAX_LOGGED];
static int hd_logged_count;
// a copy of a wide canvas that stands for this VRAM rect (Psyz_VideoKeepCanvas)
static struct {
    bool on;
    int x, y, w, h;
} hd_keep;

// Psyz_HdTexStats: counters of the frames since the last log line
#define HD_STATS_FRAMES 120
static int hd_stats_on;
static struct {
    unsigned frames, flushes, hd_prims, loads, evicts, vram_loads, res_changes;
    double hash_kb, match_ms, load_ms;
    double frame_ms, frame_max, work_ms, work_max, fin_ms, fin_max, swap_ms;
    double busy_ms, busy_max;
} hd_st;
static unsigned hd_shown[2]; // the last frame: HD draws, uploads (overlay)
static unsigned hd_frame_prims, hd_frame_loads;
static double hd_frame_upload_ms; // Hd_Load time of this frame

static u32 Hd_Fnv(int x, int y, int w, int h) {
    if (hd_stats_on) {
        hd_st.hash_kb += w * h * 2 / 1024.0;
    }
    u32 hash = 0x811C9DC5;
    for (int r = 0; r < h; r++) {
        const u8* p = (const u8*)&hd_shadow[(y + r) * VRAM_W + x];
        for (int i = 0; i < w * 2; i++) {
            hash = (hash ^ p[i]) * 0x01000193;
        }
    }
    return hash;
}

static void Hd_Mark(int x, int y, int w, int h, bool poison) {
    if (hd_keep.on && x < hd_keep.x + hd_keep.w && hd_keep.x < x + w &&
        y < hd_keep.y + hd_keep.h && hd_keep.y < y + h) {
        hd_keep.on = false;
    }
    for (int i = 0; i < hd_rect_count; i++) {
        HdRect* r = &hd_rects[i];
        if (x < r->x + r->w && r->x < x + w && y < r->y + r->h &&
            r->y < y + h) {
            if (poison) {
                r->poisoned = true;
            } else {
                r->dirty = true;
                r->poisoned = false;
            }
        }
    }
}

// clips to VRAM; returns the skipped source columns and rows
static bool Hd_Clip(int* x, int* y, int* w, int* h, int* sx, int* sy) {
    *sx = *x < 0 ? -*x : 0;
    *sy = *y < 0 ? -*y : 0;
    *x += *sx;
    *y += *sy;
    *w = MIN(*w - *sx, VRAM_W - *x);
    *h = MIN(*h - *sy, VRAM_H - *y);
    return *w > 0 && *h > 0;
}

static void Hd_ShadowLoad(const PS1_RECT* rect, const u16* p) {
    int x = rect->x, y = rect->y, w = rect->w, h = rect->h, sx, sy;
    if (!Hd_Clip(&x, &y, &w, &h, &sx, &sy)) {
        return;
    }
    for (int r = 0; r < h; r++) {
        memcpy(&hd_shadow[(y + r) * VRAM_W + x],
               p + (size_t)(sy + r) * rect->w + sx, (size_t)w * 2);
    }
    hd_st.vram_loads++;
    Hd_Mark(x, y, w, h, false);
}

static void Hd_ShadowClear(const PS1_RECT* rect, u8 r8, u8 g8, u8 b8) {
    int x = rect->x, y = rect->y, w = rect->w, h = rect->h, sx, sy;
    u16 c = (u16)((r8 >> 3) | ((g8 >> 3) << 5) | ((b8 >> 3) << 10));
    if (!Hd_Clip(&x, &y, &w, &h, &sx, &sy)) {
        return;
    }
    for (int r = 0; r < h; r++) {
        for (int i = 0; i < w; i++) {
            hd_shadow[(y + r) * VRAM_W + x + i] = c;
        }
    }
    Hd_Mark(x, y, w, h, false);
}

// rows top to bottom, as the GPU copies them
static void Hd_ShadowMove(int sx, int sy, int dx, int dy, int w, int h) {
    for (int r = 0; r < h; r++) {
        memmove(&hd_shadow[(dy + r) * VRAM_W + dx],
                &hd_shadow[(sy + r) * VRAM_W + sx], (size_t)w * 2);
    }
    Hd_Mark(dx, dy, w, h, false);
}

static bool Hd_ParseName(const char* name, HdFile* f, HdRect* r) {
    const char *key = NULL, *s;
    int n = 0, len = (int)strlen(name);
    for (s = strstr(name, "__"); s; s = strstr(s + 1, "__")) {
        key = s + 2;
    }
    if (!key || len < 4 || (SDL_strcasecmp(name + len - 4, ".png") &&
                            SDL_strcasecmp(name + len - 4, ".hdt"))) {
        return false;
    }
    memset(f, 0, sizeof(*f));
    memset(r, 0, sizeof(*r));
    f->packed = !SDL_strcasecmp(name + len - 4, ".hdt");
    f->wide = key - 2 - name >= 4 && !SDL_strncasecmp(key - 6, "_169", 4);
    if (sscanf(key, "%d_%d_%dx%d_%d_%8x%n", &r->x, &r->y, &r->w, &r->h,
               &r->bpp, &f->hash, &n) != 6) {
        return false;
    }
    key += n;
    n = 0;
    if (sscanf(key, "_c%8x%n", &f->clut, &n) == 1 && n == 10) {
        f->has_clut = true;
        key += n;
    }
    return !SDL_strcasecmp(key, f->packed ? ".hdt" : ".png") &&
           (r->bpp == 4 || r->bpp == 8 || r->bpp == 16) && r->x >= 0 &&
           r->y >= 0 && r->w > 0 && r->h > 0 && r->x < VRAM_W &&
           r->y < VRAM_H && r->w <= VRAM_W - r->x && r->h <= VRAM_H - r->y;
}

static int hd_dirs;

// Psyz_HdTexHide: the name prefixes of the files that are not used
static const char* const* hd_hide;
static int hd_hide_count;
static bool hd_hidden_hit; // the last Hd_Find passed over a hidden file

// Psyz_HdTexAfterShader: the name prefixes drawn after a screen shader
static const char* const* hd_after;
static int hd_after_count;

static bool Hd_Listed(const char* name, const char* const* prefixes, int n) {
    for (int i = 0; i < n; i++) {
        if (!strncmp(name, prefixes[i], strlen(prefixes[i]))) {
            return true;
        }
    }
    return false;
}

// the list must stay valid; a repeated call with the same list costs nothing
void Psyz_HdTexHide(const char* const* prefixes, int n) {
    if (prefixes == hd_hide && n == hd_hide_count) {
        return;
    }
    hd_hide = prefixes;
    hd_hide_count = n;
    for (int i = 0; i < hd_count; i++) {
        // path is label/name
        hd_files[i].hidden = Hd_Listed(
            strrchr(hd_files[i].path, '/') + 1, hd_hide, hd_hide_count);
    }
}

void Psyz_HdTexAfterShader(const char* const* prefixes, int n) {
    if (prefixes == hd_after && n == hd_after_count) {
        return;
    }
    hd_after = prefixes;
    hd_after_count = n;
    for (int i = 0; i < hd_count; i++) {
        hd_files[i].after = Hd_Listed(
            strrchr(hd_files[i].path, '/') + 1, hd_after, hd_after_count);
    }
}

// false in a view without canvases: nothing is drawn over the picture there
int Psyz_HdTexAfterShaderOn(void) {
    return hd_on && Fx_Carries() && ResolveVideoLayout().native;
}

// one picture into the index; mem NULL: a loose file at label/name.
// 1 added, 0 skipped (not a picture, or the key is indexed), -1 out of memory
static int Hd_AddFile(const char* label, const char* name, const u8* mem,
                      size_t msize) {
    HdFile f;
    HdRect r;
    int ri, i;
    if (!Hd_ParseName(name, &f, &r)) {
        return 0;
    }
    for (ri = 0; ri < hd_rect_count; ri++) {
        HdRect* o = &hd_rects[ri];
        if (o->x == r.x && o->y == r.y && o->w == r.w && o->h == r.h &&
            o->bpp == r.bpp) {
            break;
        }
    }
    if (ri == hd_rect_count) {
        if (hd_rect_count == HD_MAX_RECTS) {
            fprintf(stderr, "[hd] %s: too many rects\n", name);
            return 0;
        }
        r.dirty = true;
        hd_rects[hd_rect_count++] = r;
        const int d = r.bpp == 4 ? 0 : r.bpp == 8 ? 1 : 2;
        for (int y = HD_CELL_Y(r.y); y <= HD_CELL_Y(r.y + r.h - 1); y++) {
            for (int x = HD_CELL_X(r.x); x <= HD_CELL_X(r.x + r.w - 1); x++) {
                hd_cells[d][y][x] |= (uint64_t)1 << ri;
            }
        }
    }
    hd_rects[ri].play |= hd_add_play;
    for (i = 0; i < hd_count; i++) {
        HdFile* o = &hd_files[i];
        // the .png and the .hdt of a key in one folder: both, the
        // .png is the fallback
        if (o->rect == ri && o->hash == f.hash &&
            o->has_clut == f.has_clut && o->clut == f.clut &&
            o->wide == f.wide && (o->dir != hd_dirs || o->packed == f.packed)) {
            return 0;
        }
    }
    if (hd_count == hd_cap) {
        int cap = hd_cap ? hd_cap * 2 : 32;
        HdFile* p = realloc(hd_files, sizeof(*p) * cap);
        if (!p) {
            return -1;
        }
        hd_files = p;
        hd_cap = cap;
    }
    size_t n = strlen(label) + strlen(name) + 2;
    f.path = malloc(n);
    if (!f.path) {
        return -1;
    }
    snprintf(f.path, n, "%s/%s", label, name);
    f.rect = ri;
    f.dir = hd_dirs;
    f.mem = mem;
    f.msize = msize;
    const char* base = strrchr(f.path, '/') + 1;
    f.hidden = Hd_Listed(base, hd_hide, hd_hide_count);
    f.after = Hd_Listed(base, hd_after, hd_after_count);
    hd_files[hd_count++] = f;
    return 1;
}

// earlier folders win: a key already indexed is skipped
int Psyz_HdTexAddDir(const char* dir) {
    DIR* d = opendir(dir);
    struct dirent* e;
    int added = 0, packed = 0;
    hd_dirs++;
    if (!d) {
        fprintf(stderr, "[hd] %s: no folder\n", dir);
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        int ret = Hd_AddFile(dir, e->d_name, NULL, 0);
        if (ret < 0) {
            break;
        }
        if (ret) {
            added++;
            packed += hd_files[hd_count - 1].packed;
        }
    }
    closedir(d);
    fprintf(stderr, "[hd] %s: %d files (%d .hdt)\n", dir, added, packed);
    return added;
}

// files that are already in memory (linked into the program). The bytes
// must stay valid for the whole run. Same rules as a folder.
int Psyz_HdTexAddMem(const char* label, const PsyzHdMemFile* files,
                     int count) {
    int added = 0, packed = 0;
    hd_dirs++;
    for (int i = 0; i < count; i++) {
        int ret = Hd_AddFile(label, files[i].name, files[i].data,
                             files[i].size);
        if (ret < 0) {
            break;
        }
        if (ret) {
            added++;
            packed += hd_files[hd_count - 1].packed;
        }
    }
    fprintf(stderr, "[hd] %s: %d files (%d .hdt) in memory\n", label, added,
            packed);
    return added;
}

// gameplay pictures (an experiment): the rects of this folder match in play
// too (Psyz_HdTexEnable 2) and draw in the canvas at the output resolution
int Psyz_HdTexAddPlayDir(const char* dir) {
    hd_add_play = true;
    const int n = Psyz_HdTexAddDir(dir);
    hd_add_play = false;
    return n;
}

static void Hd_Release(HdFile* f, const char* why) {
    glDeleteTextures(1, &f->tex);
    f->tex = 0;
    hd_bytes -= f->bytes;
    fprintf(stderr, "[hd] %s released, %s (%u KB live)\n", f->path, why,
            (unsigned)(hd_bytes >> 10));
}

// GPU bytes of all HD textures; PSYZ_HD_BUDGET_MB sets it (tests, ports)
static size_t Hd_Budget(void) {
    static size_t budget;
    if (!budget) {
        const char* s = SDL_getenv("PSYZ_HD_BUDGET_MB");
        budget = s && atoi(s) > 0 ? (size_t)atoi(s) << 20 : HD_BUDGET;
    }
    return budget;
}

// least recently used first, never one drawn in the last HD_HOT frames (a
// palette cycle or the other half of a scene): false when the rest is hot,
// then the new one stays stock instead of two pictures taking turns
static bool Hd_Evict(size_t need) {
    while (hd_bytes + need > Hd_Budget()) {
        HdFile* old = NULL;
        for (int i = 0; i < hd_count; i++) {
            HdFile* f = &hd_files[i];
            if (f->tex && f->last_use + HD_HOT < hd_frame &&
                (!old || f->last_use < old->last_use)) {
                old = f;
            }
        }
        if (!old) {
            return false;
        }
        Hd_Release(old, "over the budget");
        hd_st.evicts++;
    }
    return true;
}

static void Hd_FreeImage(HdImage* img) {
    if (img) {
        if (img->s) {
            SDL_DestroySurface(img->s);
        }
        free(img);
    }
}

// the extra length bytes of an LZ4 token nibble of 15
static bool Hd_Lz4Len(const u8** s, const u8* se, size_t* len) {
    for (u8 b = 255; *len >= 15 && b == 255; *len += b) {
        if (*s >= se) {
            return false;
        }
        b = *(*s)++;
    }
    return true;
}

// an LZ4 block (no frame), every read and write bounds checked
static bool Hd_Lz4(const u8* s, size_t sn, u8* d, size_t dn) {
    const u8* se = s + sn;
    u8 *dp = d, *de = d + dn;
    while (s < se) {
        const unsigned tok = *s++;
        size_t len = tok >> 4;
        if (!Hd_Lz4Len(&s, se, &len)) {
            return false;
        }
        if ((size_t)(se - s) < len || (size_t)(de - dp) < len) {
            return false;
        }
        memcpy(dp, s, len);
        dp += len;
        s += len;
        if (s == se) {
            break; // the last sequence: literals only
        }
        if (se - s < 2) {
            return false;
        }
        const size_t off = s[0] | (s[1] << 8);
        s += 2;
        len = tok & 15;
        if (!Hd_Lz4Len(&s, se, &len)) {
            return false;
        }
        len += 4;
        if (!off || off > (size_t)(dp - d) || (size_t)(de - dp) < len) {
            return false;
        }
        for (const u8* m = dp - off; len; len--) {
            *dp++ = *m++; // the match may overlap its own output
        }
    }
    return dp == de;
}

static size_t Hd_LevelSize(int fmt, int w, int h) {
    return (size_t)((w + 3) / 4) * ((h + 3) / 4) * (fmt == 1 ? 8 : 16);
}

// .hdt (tools/hdtex_pack.py): "PSYZHDT1", u32 format, u16 w h levels codec,
// u32 raw and packed size (little endian), the packed levels
static HdImage* Hd_ReadPacked(const char* path, const u8* mem, size_t msize) {
    size_t n = msize;
    u8* loaded = mem ? NULL : SDL_LoadFile(path, &n);
    const u8* file = mem ? mem : loaded;
    HdImage* img = NULL;
    u32 fmt = 0, raw = 0, packed = 0;
    u16 w = 0, h = 0, levels = 0, codec = 0;
    if (file && n >= 28 && !memcmp(file, "PSYZHDT1", 8)) {
        memcpy(&fmt, file + 8, 4);
        memcpy(&w, file + 12, 2);
        memcpy(&h, file + 14, 2);
        memcpy(&levels, file + 16, 2);
        memcpy(&codec, file + 18, 2);
        memcpy(&raw, file + 20, 4);
        memcpy(&packed, file + 24, 4);
    }
    size_t want = 0;
    for (int i = 0, lw = w, lh = h; i < levels && i < 16; i++) {
        want += Hd_LevelSize((int)fmt, lw, lh);
        lw = MAX(1, lw / 2);
        lh = MAX(1, lh / 2);
    }
    if ((fmt == 1 || fmt == 3) && w && h && w <= HD_MAX_SIZE &&
        h <= HD_MAX_SIZE && levels && levels <= 16 &&
        want == raw && packed == n - 28 && codec <= 1 &&
        (codec || packed == raw)) {
        img = malloc(sizeof(*img) + raw);
    }
    if (img) {
        *img = (HdImage){(int)fmt, w, h, levels, raw, NULL, (u8*)(img + 1)};
        if (!codec) {
            memcpy(img->data, file + 28, raw);
        } else if (!Hd_Lz4(file + 28, packed, img->data, raw)) {
            free(img);
            img = NULL;
        }
    }
    if (!img) {
        fprintf(stderr, "[hd] %s: not a valid .hdt\n", path);
    }
    SDL_free(loaded);
    return img;
}

// RGBA32, premultiplied alpha, or the GPU blocks of a .hdt; any thread
static HdImage* Hd_Decode(const HdFile* f) {
    if (f->packed) {
        return Hd_ReadPacked(f->path, f->mem, f->msize);
    }
    SDL_IOStream* io = f->mem ? SDL_IOFromConstMem(f->mem, f->msize) : NULL;
    SDL_Surface* s = io ? SDL_LoadPNG_IO(io, true) : SDL_LoadPNG(f->path);
    SDL_Surface* c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32) : NULL;
    HdImage* img = c ? malloc(sizeof(*img)) : NULL;
    if (s) {
        SDL_DestroySurface(s);
    }
    if (!img) {
        fprintf(stderr, "[hd] %s: %s\n", f->path, SDL_GetError());
        if (c) {
            SDL_DestroySurface(c);
        }
        return NULL;
    }
    for (int y = 0; y < c->h; y++) {
        u8* p = (u8*)c->pixels + (size_t)y * c->pitch;
        for (int x = 0; x < c->w; x++, p += 4) {
            p[0] = (u8)((p[0] * p[3] + 127) / 255);
            p[1] = (u8)((p[1] * p[3] + 127) / 255);
            p[2] = (u8)((p[2] * p[3] + 127) / 255);
        }
    }
    *img = (HdImage){0, c->w, c->h, 1, (size_t)c->w * c->h * 4 * 4 / 3, c,
                     NULL};
    return img;
}

static int SDLCALL Hd_DecodeThread(void* p) {
    HdFile* f = p;
    f->decoded = Hd_Decode(f);
    SDL_SetAtomicInt(&f->decoding, 2);
    return 0;
}

// Platform shutdown: joins each decode thread. None may be detached: libnx has
// no detach, so its stack stays mapped, and the next program of the homebrew
// menu gets a heap with blocked pages in it and crashes.
static void Hd_WaitDecoders(void) {
    for (int i = 0; i < hd_count; i++) {
        SDL_WaitThread(hd_files[i].thread, NULL); // NULL: no thread
        hd_files[i].thread = NULL;
    }
}

// S3TC (BC1, BC3) on this GPU; checked on the GL thread at the first load
static int hd_s3tc = -1;

// async: the picture decodes on a thread, the caller draws the stock texels
// until a later call uploads it (no frame waits for a decode)
static bool Hd_Load(HdFile* f, bool async) {
    if (f->tex || f->failed) {
        return f->tex != 0;
    }
    if (hd_s3tc < 0) {
        // PSYZ_HD_NO_S3TC=1 tests the .png fallback on any GPU
        hd_s3tc =
            SDL_GL_ExtensionSupported("GL_EXT_texture_compression_s3tc") &&
            !SDL_getenv("PSYZ_HD_NO_S3TC");
        fprintf(stderr, "[hd] S3TC (.hdt files): %s\n",
                hd_s3tc ? "yes" : "no, the .png files only");
    }
    if (f->packed && !hd_s3tc) {
        f->failed = true; // Hd_Find takes the .png of the key
        return false;
    }
    const int state = SDL_GetAtomicInt(&f->decoding);
    if (state == 1 || hd_frame < f->retry) {
        return false;
    }
    // async loads share HD_UPLOAD_MS a frame: a stage start spreads its
    // uploads over a few frames instead of one long frame
    if (async && state == 2 && hd_frame_upload_ms >= HD_UPLOAD_MS) {
        return false;
    }
    Uint64 t0 = SDL_GetPerformanceCounter();
    HdImage* c;
    if (state == 2) {
        SDL_WaitThread(f->thread, NULL); // at its last return
        f->thread = NULL;
        c = f->decoded;
        f->decoded = NULL;
        SDL_SetAtomicInt(&f->decoding, 0);
    } else if (async) {
        SDL_SetAtomicInt(&f->decoding, 1);
        f->thread = SDL_CreateThread(Hd_DecodeThread, "hd", f);
        if (f->thread) {
            return false;
        }
        SDL_SetAtomicInt(&f->decoding, 0);
        c = Hd_Decode(f);
    } else {
        c = Hd_Decode(f);
    }
    f->failed = true; // until it loads
    if (!c) {
        return false;
    }
    // once: a GL query waits for the driver thread (NVIDIA)
    static GLint max_size;
    if (!max_size) {
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
    }
    int limit = MIN(max_size, HD_MAX_SIZE);
    if (c->w > limit || c->h > limit) {
        fprintf(stderr, "[hd] %s: %dx%d is larger than %d, skipped\n",
                f->path, c->w, c->h, limit);
        Hd_FreeImage(c);
        return false;
    }
    Uint64 t1 = SDL_GetPerformanceCounter();
    f->tw = c->w;
    f->th = c->h;
    f->bytes = c->size;
    if (!Hd_Evict(f->bytes)) {
        if (!f->retry) {
            fprintf(stderr,
                    "[hd] %s: no room, %u KB of %u KB drawn in the last %d "
                    "frames; stock until one is free\n",
                    f->path, (unsigned)(hd_bytes >> 10),
                    (unsigned)(Hd_Budget() >> 10), HD_HOT);
        }
        f->retry = hd_frame + 60;
        f->failed = false;
        Hd_FreeImage(c);
        return false;
    }
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {
    }
    glActiveTexture(GL_TEXTURE1);
    glGenTextures(1, &f->tex);
    glBindTexture(GL_TEXTURE_2D, f->tex);
    glTexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    f->wrap = GL_CLAMP_TO_EDGE;
    if (c->fmt) {
        // GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, _DXT5_EXT: the stored mips
        const GLenum gf = c->fmt == 1 ? 0x83F1 : 0x83F3;
        const u8* p = c->data;
        for (int i = 0, w = c->w, h = c->h; i < c->levels; i++) {
            const size_t n = Hd_LevelSize(c->fmt, w, h);
            glCompressedTexImage2D(
                GL_TEXTURE_2D, i, gf, w, h, 0, (GLsizei)n, p);
            p += n;
            w = MAX(1, w / 2);
            h = MAX(1, h / 2);
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, c->levels - 1);
    } else {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, c->s->pitch / 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, c->w, c->h, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, c->s->pixels);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    glActiveTexture(GL_TEXTURE0);
    const int fmt = c->fmt;
    Hd_FreeImage(c);
    // this sync is wanted: the upload time then holds the driver's work, so
    // HD_UPLOAD_MS spreads the uploads (without it glFinish took the cost)
    if (glGetError() != GL_NO_ERROR) {
        fprintf(stderr, "[hd] %s: the GPU refused it\n", f->path);
        glDeleteTextures(1, &f->tex);
        f->tex = 0;
        return false;
    }
    hd_bytes += f->bytes;
    f->failed = false;
    hd_st.loads++;
    hd_frame_loads++;
    const double ms =
        GetElapsedMicroseconds(t0, SDL_GetPerformanceCounter()) / 1000.0;
    hd_st.load_ms += ms;
    hd_frame_upload_ms += ms;
    fprintf(stderr,
            "[hd] %s loaded: %dx%d %s, %u KB, decode %.1f ms%s, upload %.1f "
            "ms (GL_MAX_TEXTURE_SIZE %d, %u KB live)\n",
            f->path, f->tw, f->th, fmt == 1 ? "BC1" : fmt == 3 ? "BC3" : "RGBA",
            (unsigned)(f->bytes >> 10), GetElapsedMicroseconds(t0, t1) / 1000.0,
            state == 2 ? " (on a thread before)" : "",
            GetElapsedMicroseconds(t1, SDL_GetPerformanceCounter()) / 1000.0,
            max_size, (unsigned)(hd_bytes >> 10));
    return true;
}

// the live layout, so a mode change picks the other file at the next lookup
static bool Hd_Wide(void) {
    const VideoLayout l = ResolveVideoLayout();
    return l.native && l.canvas.w * 3 > l.canvas.h * 4;
}

// clut < 0: any; a "_169" file wins on a wide canvas, is skipped elsewhere;
// a .hdt wins over the .png of its key (that one stays the fallback)
static HdFile* Hd_Find(int ri, u32 hash, long long clut) {
    HdFile *plain = NULL, *wide_f = NULL;
    int wide = -1;
    hd_hidden_hit = false;
    for (int i = 0; i < hd_count; i++) {
        HdFile* o = &hd_files[i];
        if (o->rect != ri || o->hash != hash || o->failed ||
            (clut >= 0 && o->has_clut && o->clut != (u32)clut)) {
            continue;
        }
        if (o->hidden) {
            hd_hidden_hit = true;
            continue;
        }
        if (!o->wide) {
            plain = !plain || (o->packed && !plain->packed) ? o : plain;
            continue;
        }
        if (wide < 0) {
            wide = Hd_Wide();
        }
        if (wide) {
            wide_f = !wide_f || (o->packed && !wide_f->packed) ? o : wide_f;
        }
    }
    return wide_f ? wide_f : plain;
}

int Psyz_HdTexSize(int x, int y, int w, int h, int bpp, int* tw, int* th) {
    for (int ri = 0; ri < hd_rect_count; ri++) {
        HdRect* r = &hd_rects[ri];
        if (r->x != x || r->y != y || r->w != w || r->h != h ||
            r->bpp != bpp || r->poisoned) {
            continue;
        }
        if (r->dirty) {
            r->hash = Hd_Fnv(r->x, r->y, r->w, r->h);
            r->dirty = false;
        }
        HdFile* f = Hd_Find(ri, r->hash, -1);
        if (f && Hd_Load(f, false)) {
            *tw = f->tw;
            *th = f->th;
            return 1;
        }
    }
    return 0;
}

void Psyz_HdTexEnable(int on) { hd_on = on; }

void Psyz_HdTexHoldRes(void) { hd_recent = 2; }

void Psyz_HdTexStats(int on) {
    hd_stats_on = on;
    memset(&hd_st, 0, sizeof(hd_st));
}

int Psyz_HdTexGetStats(int* draws, int* uploads) {
    *draws = (int)hd_shown[0];
    *uploads = (int)hd_shown[1];
    return hd_stats_on;
}

// at each present: t0 its start, start the end of the frame limiter wait
// (the frame's work is start..fin0), fin0/fin1 around glFinish, swap after
// the swap
static void Hd_StatsFrame(Uint64 t0, Uint64 start, Uint64 fin0, Uint64 fin1,
                          Uint64 swap, unsigned res) {
    static Uint64 last_t0;
    hd_shown[0] = hd_frame_prims;
    hd_shown[1] = hd_frame_loads;
    hd_frame_prims = hd_frame_loads = 0;
    if (!hd_stats_on) {
        return;
    }
    if (last_t0) {
        const double f = GetElapsedMicroseconds(last_t0, t0) / 1000.0;
        const double w = GetElapsedMicroseconds(start, fin0) / 1000.0;
        const double g = GetElapsedMicroseconds(fin0, fin1) / 1000.0;
        hd_st.frame_ms += f;
        hd_st.frame_max = MAX(hd_st.frame_max, f);
        hd_st.work_ms += w;
        hd_st.work_max = MAX(hd_st.work_max, w);
        hd_st.fin_ms += g;
        hd_st.fin_max = MAX(hd_st.fin_max, g);
        hd_st.busy_ms += w + g;
        hd_st.busy_max = MAX(hd_st.busy_max, w + g);
        hd_st.swap_ms += GetElapsedMicroseconds(fin1, swap) / 1000.0;
        hd_st.frames++;
    }
    last_t0 = t0;
    if (hd_st.frames < HD_STATS_FRAMES) {
        return;
    }
    const double n = hd_st.frames;
    fprintf(stderr,
            "[hd] stats %u frames: frame %.2f ms (max %.2f), busy %.2f (max "
            "%.2f) = work %.2f (max %.2f) + gpu wait %.2f (max %.2f), swap "
            "%.2f; per frame: %.0f flushes, %.1f HD prims, match %.3f ms, hash "
            "%.1f KB, %.1f VRAM uploads; loads %u (%.1f ms), evictions %u, res "
            "changes %u, %u KB live, %ux\n",
            hd_st.frames, hd_st.frame_ms / n, hd_st.frame_max,
            hd_st.busy_ms / n, hd_st.busy_max, hd_st.work_ms / n,
            hd_st.work_max, hd_st.fin_ms / n, hd_st.fin_max, hd_st.swap_ms / n,
            hd_st.flushes / n, hd_st.hd_prims / n, hd_st.match_ms / n,
            hd_st.hash_kb / n, hd_st.vram_loads / n, hd_st.loads, hd_st.load_ms,
            hd_st.evicts, hd_st.res_changes, (unsigned)(hd_bytes >> 10), res);
    memset(&hd_st, 0, sizeof(hd_st));
}

int Psyz_HdTexAllow(int x, int y, int w, int h, int bpp) {
    if (hd_allow_count == HD_MAX_ALLOW) {
        return 0;
    }
    hd_allow[hd_allow_count].x = x;
    hd_allow[hd_allow_count].y = y;
    hd_allow[hd_allow_count].w = w;
    hd_allow[hd_allow_count].h = h;
    hd_allow[hd_allow_count++].bpp = bpp;
    return 1;
}

static bool Hd_Allowed(const HdRect* r) {
    for (int i = 0; i < hd_allow_count; i++) {
        if (hd_allow[i].x == r->x && hd_allow[i].y == r->y &&
            hd_allow[i].w == r->w && hd_allow[i].h == r->h &&
            hd_allow[i].bpp == r->bpp) {
            return true;
        }
    }
    return false;
}

static void Hd_LogMiss(int ri, u32 hash, u32 clut) {
    const HdRect* r = &hd_rects[ri];
    for (int i = 0; i < hd_logged_count; i++) {
        if (hd_logged[i].rect == ri && hd_logged[i].hash == hash &&
            hd_logged[i].clut == clut) {
            return;
        }
    }
    if (hd_logged_count < HD_MAX_LOGGED) {
        hd_logged[hd_logged_count].rect = ri;
        hd_logged[hd_logged_count].hash = hash;
        hd_logged[hd_logged_count++].clut = clut;
        fprintf(stderr, "[hd] %d %d %dx%d %d: hash %08x clut %08x, no file\n",
                r->x, r->y, r->w, r->h, r->bpp, hash, clut);
    }
}

// Dump mode: the sampled rects of a frame, joined when they touch and share
// depth and CLUT, are written at frame end as PNG named by their key.
#define HD_DUMP_RECTS 512
#define HD_DUMP_MAX 2000
typedef struct {
    int x0, y0, x1, y1, bpp; // halfwords, end exclusive
    u16 clut;
} HdDumpRect;
static char* hd_dump_dir;
static HdDumpRect hd_dump[HD_DUMP_RECTS];
static int hd_dump_count, hd_dumped;
static struct {
    int x, y, w, h, bpp;
    u32 hash, clut;
} * hd_dump_keys;

int Psyz_HdTexDump(const char* dir) {
    free(hd_dump_dir);
    hd_dump_dir = dir ? SDL_strdup(dir) : NULL;
    if (hd_dump_dir && !hd_dump_keys) {
        hd_dump_keys = malloc(sizeof(*hd_dump_keys) * HD_DUMP_MAX);
    }
    if (hd_dump_dir) {
        SDL_CreateDirectory(hd_dump_dir);
        fprintf(stderr, "[hd] dump to %s\n", hd_dump_dir);
    }
    return hd_dump_dir && hd_dump_keys ? 0 : -1;
}

static void Hd_DumpAdd(HdDumpRect r) {
    for (int i = 0; i < hd_dump_count; i++) {
        HdDumpRect* o = &hd_dump[i];
        if (o->bpp == r.bpp && o->clut == r.clut && r.x0 <= o->x1 &&
            o->x0 <= r.x1 && r.y0 <= o->y1 && o->y0 <= r.y1) {
            r.x0 = MIN(r.x0, o->x0);
            r.y0 = MIN(r.y0, o->y0);
            r.x1 = MAX(r.x1, o->x1);
            r.y1 = MAX(r.y1, o->y1);
            *o = hd_dump[--hd_dump_count];
            i = -1; // the grown rect may touch an earlier one
        }
    }
    if (hd_dump_count < HD_DUMP_RECTS) {
        hd_dump[hd_dump_count++] = r;
    }
}

static u32 Hd_Rgba(u16 c) {
    u32 r = (c & 31) * 255 / 31, g = ((c >> 5) & 31) * 255 / 31,
        b = ((c >> 10) & 31) * 255 / 31;
    return c ? r | g << 8 | b << 16 | 0xFF000000u : 0;
}

static void Hd_DumpWrite(const HdDumpRect* d) {
    const int w = d->x1 - d->x0, h = d->y1 - d->y0;
    const int shift = d->bpp == 4 ? 2 : d->bpp == 8 ? 1 : 0;
    const int cx = (d->clut & 63) * 16, cy = (d->clut >> 6) & 511;
    const int colors = d->bpp == 4 ? 16 : 256;
    const u32 hash = Hd_Fnv(d->x0, d->y0, w, h);
    const u32 clut = d->bpp < 16 ? Hd_Fnv(cx, cy, MIN(colors, VRAM_W - cx), 1) : 0;
    for (int i = 0; i < hd_dumped; i++) {
        if (hd_dump_keys[i].x == d->x0 && hd_dump_keys[i].y == d->y0 &&
            hd_dump_keys[i].w == w && hd_dump_keys[i].h == h &&
            hd_dump_keys[i].bpp == d->bpp && hd_dump_keys[i].hash == hash &&
            hd_dump_keys[i].clut == clut) {
            return;
        }
    }
    if (hd_dumped == HD_DUMP_MAX) {
        return;
    }
    hd_dump_keys[hd_dumped].x = d->x0;
    hd_dump_keys[hd_dumped].y = d->y0;
    hd_dump_keys[hd_dumped].w = w;
    hd_dump_keys[hd_dumped].h = h;
    hd_dump_keys[hd_dumped].bpp = d->bpp;
    hd_dump_keys[hd_dumped].hash = hash;
    hd_dump_keys[hd_dumped++].clut = clut;
    const int tw = w << shift;
    SDL_Surface* s = SDL_CreateSurface(tw, h, SDL_PIXELFORMAT_RGBA32);
    if (!s) {
        return;
    }
    for (int y = 0; y < h; y++) {
        const u16* row = &hd_shadow[(d->y0 + y) * VRAM_W + d->x0];
        u32* out = (u32*)((u8*)s->pixels + (size_t)y * s->pitch);
        for (int x = 0; x < tw; x++) {
            u16 hw = row[x >> shift];
            if (shift) {
                const int bits = 16 >> shift; // 4 or 8
                const int idx = (hw >> ((x & ((1 << shift) - 1)) * bits)) &
                                ((1 << bits) - 1);
                hw = cx + idx < VRAM_W ? hd_shadow[cy * VRAM_W + cx + idx] : 0;
            }
            out[x] = Hd_Rgba(hw); // RGBA32 is R first in memory (LE)
        }
    }
    char path[512];
    char clut_part[16] = "";
    if (d->bpp < 16) {
        snprintf(clut_part, sizeof(clut_part), "_c%08x", clut);
    }
    snprintf(path, sizeof(path), "%s/dump__%d_%d_%dx%d_%d_%08x%s.png",
             hd_dump_dir, d->x0, d->y0, w, h, d->bpp, hash, clut_part);
    if (!SDL_SavePNG(s, path)) {
        fprintf(stderr, "[hd] %s: %s\n", path, SDL_GetError());
    }
    SDL_DestroySurface(s);
}

static void Hd_EndFrame(void) {
    for (int i = 0; hd_dump_dir && hd_dump_keys && i < hd_dump_count; i++) {
        Hd_DumpWrite(&hd_dump[i]);
    }
    hd_dump_count = 0;
    hd_frame_upload_ms = 0;
    // the allow-listed PNGs (dialogue portraits) go together when none of
    // them was drawn for HD_ALLOW_KEEP frames: the scene is over
    unsigned last = 0;
    for (int i = 0; i < hd_count; i++) {
        HdFile* f = &hd_files[i];
        if (f->tex && f->last_use > last && Hd_Allowed(&hd_rects[f->rect])) {
            last = f->last_use;
        }
    }
    for (int i = 0; i < hd_count; i++) {
        HdFile* f = &hd_files[i];
        if (f->tex && Hd_Allowed(&hd_rects[f->rect]) && last &&
            last + HD_ALLOW_KEEP < hd_frame) {
            Hd_Release(f, "the scene is over");
        } else if (f->tex && hd_rects[f->rect].play &&
                   f->last_use + HD_IDLE < hd_frame) {
            // a background of an earlier stage; menus stay (LRU at the
            // budget): a .png menu would decode again on every return
            Hd_Release(f, "not drawn for 30 s");
        }
    }
    // preload: a play rect that an upload changed gets its pictures on the
    // decode threads now, so the first draw finds them (no stock frames)
    for (int ri = 0; hd_on && ri < hd_rect_count; ri++) {
        HdRect* r = &hd_rects[ri];
        if (!r->play || !r->dirty || r->poisoned) {
            continue;
        }
        r->hash = Hd_Fnv(r->x, r->y, r->w, r->h);
        r->dirty = false;
        HdFile* best = Hd_Find(ri, r->hash, -1);
        for (int i = 0; best && i < hd_count; i++) {
            HdFile* f = &hd_files[i];
            // every palette of the picture (the palette cycles), one format
            if (f->rect == ri && f->hash == r->hash && !f->tex && !f->failed &&
                !f->hidden &&
                f->packed == best->packed && f->wide == best->wide &&
                !SDL_GetAtomicInt(&f->decoding)) {
                Hd_Load(f, true);
            }
        }
    }
}

// a 16-bit primitive that samples inside the kept rect
static bool Hd_KeepMatch(const Vertex* v, int nv) {
    const u16 t = v[0].t;
    const int tpage = t & 0x1FF;
    if ((t & TPAGE_NOTEXTURE) || ((tpage >> 7) & 3) < 2 ||
        v[0].twin != TWIN_PACK(0xFF, 0xFF, 0, 0)) {
        return false;
    }
    const int px = (tpage & 15) * 64, py = ((tpage >> 4) & 1) * 256;
    int u0 = v[0].u, u1 = u0, v0 = v[0].v, v1 = v0;
    for (int i = 1; i < nv; i++) {
        u0 = MIN(u0, v[i].u);
        u1 = MAX(u1, v[i].u);
        v0 = MIN(v0, v[i].v);
        v1 = MAX(v1, v[i].v);
    }
    return px + u0 >= hd_keep.x && px + u1 <= hd_keep.x + hd_keep.w &&
           py + v0 >= hd_keep.y && py + v1 <= hd_keep.y + hd_keep.h;
}

// v: the vertices of one textured primitive, as Draw_PushPrim wrote them
static const HdDraw* Hd_MatchPrim(const Vertex* v, int nv) {
    const u16 t = v[0].t;
    const unsigned twin = v[0].twin;
    // a texture window repeats a power-of-two box: the rect must be it
    const int wax = twin & 0xFF, way = (twin >> 8) & 0xFF;
    const bool win = twin != TWIN_PACK(0xFF, 0xFF, 0, 0);
    if ((t & TPAGE_NOTEXTURE) ||
        (win && ((wax & (wax + 1)) || (way & (way + 1))))) {
        return NULL;
    }
    const int tpage = t & 0x1FF;
    if (v[0].a == 0x80 && (tpage & 0x60) == 0x40) {
        return NULL; // subtract blend: two passes, left stock
    }
    const int depth = MIN((tpage >> 7) & 3, 2);
    const int bpp = 4 << depth, shift = 2 - depth; // texels per halfword
    const int px = (tpage & 15) * 64, py = ((tpage >> 4) & 1) * 256;
    int u0 = v[0].u, u1 = u0, v0 = v[0].v, v1 = v0;
    for (int i = 1; i < nv; i++) {
        u0 = MIN(u0, v[i].u);
        u1 = MAX(u1, v[i].u);
        v0 = MIN(v0, v[i].v);
        v1 = MAX(v1, v[i].v);
    }
    if (win) {
        u0 = (twin >> 16) & 0xFF;
        v0 = twin >> 24;
        u1 = u0 + wax + 1;
        v1 = v0 + way + 1;
    }
    // the far edge is not sampled; a flat box samples one texel
    if (u1 == u0) {
        u1++;
    }
    if (v1 == v0) {
        v1++;
    }
    const int hx0 = px + (u0 >> shift), hx1 = px + ((u1 - 1) >> shift);
    const int hy0 = py + v0, hy1 = py + v1 - 1;
    if (hd_dump_dir) {
        Hd_DumpAdd((HdDumpRect){hx0, hy0, MIN(hx1 + 1, VRAM_W),
                                MIN(hy1 + 1, VRAM_H), bpp,
                                bpp < 16 ? v[0].c : 0});
    }
    bool have_clut = false;
    u32 clut_hash = 0;
    // a rect that holds the box holds its first halfword, so it has a bit in
    // that cell; the bits are walked in index order
    uint64_t left = hd_cells[depth][HD_CELL_Y(hy0)][HD_CELL_X(hx0)];
    for (int ri = 0; left; ri++, left >>= 1) {
        if (!(left & 1)) {
            continue;
        }
        HdRect* r = &hd_rects[ri];
        if (r->bpp != bpp || hx0 < r->x || hx1 >= r->x + r->w || hy0 < r->y ||
            hy1 >= r->y + r->h || r->poisoned ||
            (win && (hx0 != r->x || hx1 + 1 != r->x + r->w || hy0 != r->y ||
                     hy1 + 1 != r->y + r->h)) ||
            (hd_on == 2 && !Hd_Allowed(r) && !r->play)) {
            continue;
        }
        if (r->dirty) {
            r->hash = Hd_Fnv(r->x, r->y, r->w, r->h);
            r->dirty = false;
        }
        if (!have_clut && bpp < 16) {
            const int cx = (v[0].c & 63) * 16, cy = (v[0].c >> 6) & 511;
            clut_hash = Hd_Fnv(cx, cy, MIN(bpp == 4 ? 16 : 256, VRAM_W - cx), 1);
            have_clut = true;
        }
        HdFile* f = Hd_Find(ri, r->hash, clut_hash);
        if (!f) {
            if (!hd_hidden_hit) {
                Hd_LogMiss(ri, r->hash, clut_hash);
            }
            continue;
        }
        if (!Hd_Load(f, hd_on == 2)) {
            continue;
        }
        if (f->last_use + 2 < hd_frame) {
            fprintf(stderr, "[hd] %s on\n", f->path);
        }
        f->last_use = hd_frame;
        // a screen shader takes the whole picture: only the files of
        // Psyz_HdTexAfterShader get an HD pass over it
        hd_draw.over = (hd_on == 2 && !r->play && !Fx_Active()) ||
                       (f->after && Fx_Carries());
        if (!hd_draw.over) {
            hd_recent = 2; // the overlay (mode 2) keeps the resolution
        }
        const float ox = (float)((r->x - px) * (1 << shift));
        const float oy = (float)(r->y - py);
        const float sw = (float)(r->w * (1 << shift)), sh = (float)r->h;
        const float hx = 0.5f / (float)f->tw, hy = 0.5f / (float)f->th;
        float c[4] = {(u0 - ox) / sw + hx, (v0 - oy) / sh + hy,
                      (u1 - ox) / sw - hx, (v1 - oy) / sh - hy};
        if (c[0] > c[2]) {
            c[0] = c[2] = (c[0] + c[2]) / 2;
        }
        if (c[1] > c[3]) {
            c[1] = c[3] = (c[1] + c[3]) / 2;
        }
        hd_draw.tex = f->tex;
        hd_draw.file = (int)(f - hd_files);
        hd_draw.map[0] = ox;
        hd_draw.map[1] = oy;
        hd_draw.map[2] = sw;
        hd_draw.map[3] = sh;
        if (win) {
            c[0] = -1.0f; // the shader repeats the PNG
        }
        memcpy(hd_draw.clamp, c, sizeof(c));
        return &hd_draw;
    }
    return NULL;
}

#endif
