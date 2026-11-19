#ifndef HDTEX_H
#define HDTEX_H

// HD texture replacement: loose PNG files that replace a VRAM rectangle.
// File name: <free text>__<x>_<y>_<w>x<h>_<bpp>_<hash8>[_c<clut8>].png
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
#define HD_BUDGET ((size_t)64 << 20) // RGBA bytes with mipmaps
#define HD_MAX_SIZE 2048

typedef struct {
    int x, y, w, h, bpp;
    u32 hash;
    bool dirty;    // an upload touched it: hash again at the next sample
    bool poisoned; // a draw wrote into it: no HD until the next upload
} HdRect;

typedef struct {
    int rect;
    u32 hash, clut;
    bool has_clut, failed, wide;
    char* path;
    GLuint tex;
    int tw, th;
    size_t bytes;
    unsigned last_use;
    SDL_AtomicInt decoding; // 1: on the thread, 2: done in decoded
    SDL_Surface* decoded;
} HdFile;

typedef struct {
    GLuint tex;
    float map[4];   // rect origin and size in texels, relative to the page
    float clamp[4]; // primitive UV box in PNG coordinates
} HdDraw;

static u16 hd_shadow[VRAM_W * VRAM_H]; // CPU copy of VRAM, kept from boot
static HdRect hd_rects[HD_MAX_RECTS];
static int hd_rect_count;
static HdFile* hd_files;
static int hd_count, hd_cap;
static HdDraw hd_draw;
static const HdDraw* hd_cur; // the HD primitive of the next flush
static int hd_recent;        // frames left in which HD forces AUTO resolution
static bool hd_res_failed;
static int hd_on = 1; // Psyz_HdTexEnable: 0 off, 1 all, 2 Psyz_HdTexAllow only
#define HD_MAX_ALLOW 8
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

static u32 Hd_Fnv(int x, int y, int w, int h) {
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
    if (!key || len < 4 || SDL_strcasecmp(name + len - 4, ".png")) {
        return false;
    }
    memset(f, 0, sizeof(*f));
    memset(r, 0, sizeof(*r));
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
    return !SDL_strcasecmp(key, ".png") &&
           (r->bpp == 4 || r->bpp == 8 || r->bpp == 16) && r->x >= 0 &&
           r->y >= 0 && r->w > 0 && r->h > 0 && r->x + r->w <= VRAM_W &&
           r->y + r->h <= VRAM_H;
}

// earlier folders win: a key already indexed is skipped
int Psyz_HdTexAddDir(const char* dir) {
    DIR* d = opendir(dir);
    struct dirent* e;
    int added = 0;
    if (!d) {
        fprintf(stderr, "[hd] %s: no folder\n", dir);
        return 0;
    }
    while ((e = readdir(d)) != NULL) {
        HdFile f;
        HdRect r;
        int ri, i;
        if (!Hd_ParseName(e->d_name, &f, &r)) {
            continue;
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
                fprintf(stderr, "[hd] %s: too many rects\n", e->d_name);
                continue;
            }
            r.dirty = true;
            hd_rects[hd_rect_count++] = r;
        }
        for (i = 0; i < hd_count; i++) {
            HdFile* o = &hd_files[i];
            if (o->rect == ri && o->hash == f.hash &&
                o->has_clut == f.has_clut && o->clut == f.clut &&
                o->wide == f.wide) {
                break;
            }
        }
        if (i < hd_count) {
            continue;
        }
        if (hd_count == hd_cap) {
            int cap = hd_cap ? hd_cap * 2 : 32;
            HdFile* p = realloc(hd_files, sizeof(*p) * cap);
            if (!p) {
                break;
            }
            hd_files = p;
            hd_cap = cap;
        }
        size_t n = strlen(dir) + strlen(e->d_name) + 2;
        f.path = malloc(n);
        if (!f.path) {
            break;
        }
        snprintf(f.path, n, "%s/%s", dir, e->d_name);
        f.rect = ri;
        hd_files[hd_count++] = f;
        added++;
    }
    closedir(d);
    fprintf(stderr, "[hd] %s: %d files\n", dir, added);
    return added;
}

static void Hd_Evict(size_t need) {
    while (hd_bytes + need > HD_BUDGET) {
        HdFile* old = NULL;
        for (int i = 0; i < hd_count; i++) {
            HdFile* f = &hd_files[i];
            if (f->tex && f->last_use != hd_frame &&
                (!old || f->last_use < old->last_use)) {
                old = f;
            }
        }
        if (!old) {
            return;
        }
        glDeleteTextures(1, &old->tex);
        old->tex = 0;
        hd_bytes -= old->bytes;
    }
}

// RGBA32, premultiplied alpha; any thread
static SDL_Surface* Hd_Decode(const char* path) {
    SDL_Surface* s = SDL_LoadPNG(path);
    SDL_Surface* c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (s) {
        SDL_DestroySurface(s);
    }
    if (!c) {
        fprintf(stderr, "[hd] %s: %s\n", path, SDL_GetError());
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
    return c;
}

static int SDLCALL Hd_DecodeThread(void* p) {
    HdFile* f = p;
    f->decoded = Hd_Decode(f->path);
    SDL_SetAtomicInt(&f->decoding, 2);
    return 0;
}

// async: the PNG decodes on a thread, the caller draws the stock texels
// until a later call uploads it (no frame waits for a decode)
static bool Hd_Load(HdFile* f, bool async) {
    if (f->tex || f->failed) {
        return f->tex != 0;
    }
    const int state = SDL_GetAtomicInt(&f->decoding);
    if (state == 1) {
        return false;
    }
    Uint64 t0 = SDL_GetPerformanceCounter();
    SDL_Surface* c;
    if (state == 2) {
        c = f->decoded;
        f->decoded = NULL;
        SDL_SetAtomicInt(&f->decoding, 0);
    } else if (async) {
        SDL_SetAtomicInt(&f->decoding, 1);
        SDL_Thread* t = SDL_CreateThread(Hd_DecodeThread, "hd", f);
        if (t) {
            SDL_DetachThread(t);
            return false;
        }
        SDL_SetAtomicInt(&f->decoding, 0);
        c = Hd_Decode(f->path);
    } else {
        c = Hd_Decode(f->path);
    }
    f->failed = true; // until it loads
    if (!c) {
        return false;
    }
    GLint max_size = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
    int limit = MIN(max_size, HD_MAX_SIZE);
    if (c->w > limit || c->h > limit) {
        fprintf(stderr, "[hd] %s: %dx%d is larger than %d, skipped\n",
                f->path, c->w, c->h, limit);
        SDL_DestroySurface(c);
        return false;
    }
    Uint64 t1 = SDL_GetPerformanceCounter();
    f->tw = c->w;
    f->th = c->h;
    f->bytes = (size_t)c->w * c->h * 4 * 4 / 3;
    Hd_Evict(f->bytes);
    glActiveTexture(GL_TEXTURE1);
    glGenTextures(1, &f->tex);
    glBindTexture(GL_TEXTURE_2D, f->tex);
    glTexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, c->pitch / 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, c->w, c->h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, c->pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glGenerateMipmap(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    SDL_DestroySurface(c);
    hd_bytes += f->bytes;
    f->failed = false;
    fprintf(stderr,
            "[hd] %s loaded: %dx%d, %u KB, decode %.1f ms%s, upload %.1f ms "
            "(GL_MAX_TEXTURE_SIZE %d, %u KB live)\n",
            f->path, f->tw, f->th, (unsigned)(f->bytes >> 10),
            GetElapsedMicroseconds(t0, t1) / 1000.0,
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

// clut < 0: any; a "_169" file wins on a wide canvas, is skipped elsewhere
static HdFile* Hd_Find(int ri, u32 hash, long long clut) {
    HdFile* plain = NULL;
    int wide = -1;
    for (int i = 0; i < hd_count; i++) {
        HdFile* o = &hd_files[i];
        if (o->rect != ri || o->hash != hash || o->failed ||
            (clut >= 0 && o->has_clut && o->clut != (u32)clut)) {
            continue;
        }
        if (!o->wide) {
            plain = plain ? plain : o;
            continue;
        }
        if (wide < 0) {
            wide = Hd_Wide();
        }
        if (wide) {
            return o;
        }
    }
    return plain;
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
    // the allow-listed PNGs (dialogue portraits) go together when none of
    // them was drawn for HD_ALLOW_KEEP frames: the scene is over
    unsigned last = 0;
    for (int i = 0; i < hd_count; i++) {
        HdFile* f = &hd_files[i];
        if (f->tex && f->last_use > last && Hd_Allowed(&hd_rects[f->rect])) {
            last = f->last_use;
        }
    }
    for (int i = 0; last && last + HD_ALLOW_KEEP < hd_frame && i < hd_count;
         i++) {
        HdFile* f = &hd_files[i];
        if (f->tex && Hd_Allowed(&hd_rects[f->rect])) {
            glDeleteTextures(1, &f->tex);
            f->tex = 0;
            hd_bytes -= f->bytes;
            fprintf(stderr, "[hd] %s released (%u KB live)\n", f->path,
                    (unsigned)(hd_bytes >> 10));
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
    if ((t & TPAGE_NOTEXTURE) || v[0].twin != TWIN_PACK(0xFF, 0xFF, 0, 0)) {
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
    for (int ri = 0; ri < hd_rect_count; ri++) {
        HdRect* r = &hd_rects[ri];
        if (r->bpp != bpp || hx0 < r->x || hx1 >= r->x + r->w || hy0 < r->y ||
            hy1 >= r->y + r->h || r->poisoned ||
            (hd_on == 2 && !Hd_Allowed(r))) {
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
            Hd_LogMiss(ri, r->hash, clut_hash);
            continue;
        }
        if (!Hd_Load(f, hd_on == 2)) {
            continue;
        }
        if (f->last_use + 2 < hd_frame) {
            fprintf(stderr, "[hd] %s on\n", f->path);
        }
        f->last_use = hd_frame;
        if (hd_on != 2) {
            hd_recent = 2; // mode 2 draws at the current resolution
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
        hd_draw.map[0] = ox;
        hd_draw.map[1] = oy;
        hd_draw.map[2] = sw;
        hd_draw.map[3] = sh;
        memcpy(hd_draw.clamp, c, sizeof(c));
        return &hd_draw;
    }
    return NULL;
}

#endif
