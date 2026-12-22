// glslp.h: runs RetroArch .glslp presets and their .glsl shaders unmodified.
// An own implementation of the public preset format, see libretro's
// documentation (docs.libretro.com, "GLSL shaders" and "Shader presets").
// It holds no RetroArch code. The shaders it loads keep their own licences.
//
// This Source Code Form is subject to the terms of the Mozilla Public License,
// v. 2.0 (the LICENSE file next to this one).
//
// Only use via #include from sdl3_gl.c, after the GL and SDL headers.
// Not done: feedback passes, .cg/.slang, .jpg and other non-PNG textures.
#ifndef GLSLP_H
#define GLSLP_H

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#ifndef GL_CLAMP_TO_BORDER
#define GL_CLAMP_TO_BORDER 0x812D
#endif
#ifndef GL_FRAMEBUFFER_SRGB
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#endif

#define GLSLP_PASSES 32
#define GLSLP_LUTS 16
#define GLSLP_PARAMS 256
#define GLSLP_UNITS 32
#define GLSLP_HIST 8 // the current picture and Prev..Prev6
#define GLSLP_KEYS 4096
#define GLSLP_FILES 32
#define GLSLP_DEPTH 8
#define GLSLP_PATH 1024
#define GLSLP_FILE_MAX (4 * 1024 * 1024)

// what a texture or a size refers to: >= 0 the output of that pass, else
#define GLSLP_SRC(k) (-1 - (k)) // the source picture k frames ago
#define GLSLP_LUT(l) (64 + (l))
#define GLSLP_NONE (-1000)

enum {
    GLSLP_B_SIZE,
    GLSLP_B_OUTPUT,
    GLSLP_B_FINAL,
    GLSLP_B_FRAME,
    GLSLP_B_PARAM
};
typedef struct {
    GLint loc;
    GLenum type;
    short kind, ref; // ref: of a size, or the parameter
} GlslpBind;

typedef struct {
    char* body; // the source, without #version and #pragma parameter
    char name[64], alias[64];
    int first; // the first pass of its preset
    bool linear, mipmap, fp, srgb, scaled;
    GLenum wrap;
    unsigned fmod;
    int type[2]; // 0 source, 1 viewport, 2 absolute, 3 original
    float scale[2];
    GLuint prog, vao;
    int ntex, nbind, nconst;
    short tex[GLSLP_UNITS]; // unit -> ref; unit 0 is the input
    GlslpBind* bind;
    struct {
        short id;
        float value;
    }* consts; // parameters compiled in as constants
    GLuint out, fbo; // 0: draws to the window
    int w, h;
} GlslpPass;

static struct {
    int npass, nlut, nparam, nhist, head;
    bool es, filled, broken;
    GlslpPass pass[GLSLP_PASSES];
    struct {
        char name[64];
        int first;
        GLuint tex;
    } lut[GLSLP_LUTS];
    PsyzShaderParam param[GLSLP_PARAMS];
    GLuint vbo, hist[GLSLP_HIST], hist_fbo[GLSLP_HIST];
    int gw, gh, dw, dh, max_size;
    unsigned frame;
    char header[512];
} glslp;
static char glslp_error[512];

static const char* Glslp_Error(void) { return glslp_error; }
static int Glslp_ParamCount(void) { return glslp.nparam; }
static PsyzShaderParam* Glslp_Param(int i) {
    return i >= 0 && i < glslp.nparam ? &glslp.param[i] : NULL;
}

static bool Glslp_Fail(const char* what, const char* arg) {
    snprintf(glslp_error, sizeof(glslp_error), "%.90s: %.400s", what, arg);
    return false;
}

// ---- preset files

typedef struct {
    const char *key, *val, *from; // from: the file that holds the line
    int depth;
} GlslpKey;
typedef struct {
    GlslpKey key[GLSLP_KEYS];
    char* buf[GLSLP_FILES * 2];
    int nkey, nbuf, nfile;
} GlslpCfg;

static char* Glslp_ReadFile(const char* path) {
    SDL_IOStream* io = SDL_IOFromFile(path, "rb");
    if (!io) {
        Glslp_Fail("cannot open", path);
        return NULL;
    }
    const long long n = (long long)SDL_GetIOSize(io);
    char* b = n > 0 && n <= GLSLP_FILE_MAX ? malloc((size_t)n + 1) : NULL;
    if (b && SDL_ReadIO(io, b, (size_t)n) != (size_t)n) {
        free(b);
        b = NULL;
    }
    SDL_CloseIO(io);
    if (b) {
        b[n] = 0;
    } else {
        Glslp_Fail("empty, over 4 MB or unreadable", path);
    }
    return b;
}

// rel is relative to the folder of the file `from`
static bool Glslp_Join(char* out, const char* from, const char* rel) {
    int dir = 0;
    if (rel[0] != '/' && rel[0] != '\\' && !strchr(rel, ':')) {
        for (int i = 0; from[i]; i++) {
            if (from[i] == '/' || from[i] == '\\') {
                dir = i + 1;
            }
        }
    }
    if (snprintf(out, GLSLP_PATH, "%.*s%s", dir, from, rel) >= GLSLP_PATH) {
        return Glslp_Fail("path too long", rel);
    }
    for (char* p = out; *p; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    return true;
}

static bool Glslp_Parse(GlslpCfg* c, const char* path, int depth) {
    if (depth > GLSLP_DEPTH || c->nfile >= GLSLP_FILES) {
        return Glslp_Fail("#reference nested too deep", path);
    }
    char* text = Glslp_ReadFile(path);
    if (!text) {
        return false;
    }
    char* from = malloc(strlen(path) + 1);
    if (!from) {
        free(text);
        return Glslp_Fail("out of memory", path);
    }
    strcpy(from, path);
    c->buf[c->nbuf++] = text;
    c->buf[c->nbuf++] = from;
    c->nfile++;
    if (!strncmp(text, "\xEF\xBB\xBF", 3)) {
        text += 3;
    }
    for (char *line = text, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) {
            *next++ = 0;
        }
        line += strspn(line, " \t\r");
        if (!strncmp(line, "#reference", 10)) {
            char* ref = line + 10 + strspn(line + 10, " \t\"");
            ref[strcspn(ref, "\"\r")] = 0;
            char sub[GLSLP_PATH];
            if (!Glslp_Join(sub, from, ref) ||
                !Glslp_Parse(c, sub, depth + 1)) {
                return false;
            }
            continue;
        }
        char* eq = strchr(line, '=');
        if (*line == '#' || !strncmp(line, "//", 2) || !eq) {
            continue;
        }
        char* end = eq;
        while (end > line && (end[-1] == ' ' || end[-1] == '\t')) {
            end--;
        }
        *end = 0;
        char* val = eq + 1 + strspn(eq + 1, " \t");
        if (*val == '"') {
            val++;
            val[strcspn(val, "\"\r")] = 0;
        } else {
            end = val + strcspn(val, "#\r");
            char* slash = strstr(val, "//");
            if (slash && slash < end) {
                end = slash;
            }
            while (end > val && (end[-1] == ' ' || end[-1] == '\t')) {
                end--;
            }
            *end = 0;
        }
        if (c->nkey >= GLSLP_KEYS) {
            return Glslp_Fail("too many keys", path);
        }
        c->key[c->nkey++] = (GlslpKey){line, val, from, depth};
    }
    return true;
}

// the file that references overrides the referenced one; else the first wins
static const GlslpKey* Glslp_Find(const GlslpCfg* c, const char* key) {
    const GlslpKey* best = NULL;
    for (int i = 0; i < c->nkey; i++) {
        if ((!best || c->key[i].depth < best->depth) &&
            !strcmp(c->key[i].key, key)) {
            best = &c->key[i];
        }
    }
    return best;
}

static const GlslpKey* Glslp_FindN(const GlslpCfg* c, const char* key, int n) {
    char name[96];
    snprintf(name, sizeof(name), "%s%d", key, n);
    return Glslp_Find(c, name);
}

static const char* Glslp_Str(const GlslpKey* k) { return k ? k->val : ""; }

static bool Glslp_Bool(const GlslpKey* k, bool def) {
    const char* v = Glslp_Str(k);
    if (!SDL_strcasecmp(v, "true") || !strcmp(v, "1")) {
        return true;
    }
    if (!SDL_strcasecmp(v, "false") || !strcmp(v, "0")) {
        return false;
    }
    return def;
}

static GLenum Glslp_Wrap(const GlslpKey* k) {
    const char* v = Glslp_Str(k);
    if (!strcmp(v, "repeat")) {
        return GL_REPEAT;
    }
    if (!strcmp(v, "mirrored_repeat")) {
        return GL_MIRRORED_REPEAT;
    }
    if (!strcmp(v, "clamp_to_edge") || glslp.es) {
        return GL_CLAMP_TO_EDGE;
    }
    return GL_CLAMP_TO_BORDER;
}

// ---- shader sources

static bool Glslp_WordChar(char c) {
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9');
}

static bool Glslp_Ident(const char* s) {
    const char* p = s;
    while (Glslp_WordChar(*p)) {
        p++;
    }
    return !*p && p > s && !(*s >= '0' && *s <= '9');
}

static int Glslp_FindParam(const char* id) {
    for (int i = 0; i < glslp.nparam; i++) {
        if (!strcmp(glslp.param[i].id, id)) {
            return i;
        }
    }
    return -1;
}

// p: the text after "#pragma parameter": id "desc" def min max [step]
static bool Glslp_Pragma(const char* p) {
    PsyzShaderParam q = {0};
    p += strspn(p, " \t");
    const size_t n = strcspn(p, " \t\"\r");
    if (!n || n >= sizeof(q.id)) {
        return true;
    }
    memcpy(q.id, p, n);
    const char* desc = strchr(p + n, '"');
    const char* end = desc ? strchr(desc + 1, '"') : NULL;
    if (!end || !Glslp_Ident(q.id) || Glslp_FindParam(q.id) >= 0) {
        return true;
    }
    snprintf(q.desc, sizeof(q.desc), "%.*s", (int)(end - desc - 1), desc + 1);
    float v[4];
    int got = 0;
    for (p = end + 1; got < 4; got++) {
        char* stop;
        v[got] = (float)SDL_strtod(p, &stop);
        if (stop == p) {
            break;
        }
        p = stop;
    }
    if (got < 3) {
        return true;
    }
    if (glslp.nparam >= GLSLP_PARAMS) {
        return Glslp_Fail("over 256 parameters", q.id);
    }
    q.value = q.def = v[0];
    q.min = v[1];
    q.max = v[2];
    q.step = got > 3 ? v[3] : 0.1f * (v[2] - v[1]);
    glslp.param[glslp.nparam++] = q;
    return true;
}

// takes the parameters and blanks their lines and the #version lines
static bool Glslp_Prepare(char* p) {
    while (*p) {
        char* end = p + strcspn(p, "\n");
        char* q = p + strspn(p, " \t");
        if (*q == '#') {
            q += 1 + strspn(q + 1, " \t");
            if (!strncmp(q, "version", 7)) {
                memset(p, ' ', end - p);
            } else if (!strncmp(q, "pragma", 6)) {
                q += 6 + strspn(q + 6, " \t");
                if (!strncmp(q, "parameter", 9)) {
                    const char save = *end;
                    *end = 0;
                    const bool ok = Glslp_Pragma(q + 9);
                    *end = save;
                    if (!ok) {
                        return false;
                    }
                    memset(p, ' ', end - p);
                }
            }
        }
        p = *end ? end + 1 : end;
    }
    return true;
}

// the next word of p, returns the text after it
static const char* Glslp_Word(const char* p, char word[64]) {
    p += strspn(p, " \t\r\n");
    size_t n = 0;
    while (Glslp_WordChar(p[n])) {
        n++;
    }
    snprintf(word, 64, "%.*s", (int)(n < 63 ? n : 63), p);
    return p + n;
}

// A global that is initialised from a constant parameter (or from another such
// global) must be "const" itself. Takes and frees src.
static char* Glslp_ConstGlobals(char* src) {
    const size_t len = strlen(src);
    char* code = malloc(len + 1); // src without comments and # lines
    char* out = malloc(len * 2 + 64);
    if (!code || !out) {
        free(code);
        free(out);
        free(src);
        return NULL;
    }
    memcpy(code, src, len + 1);
    for (char* p = code; *p;) {
        size_t n = 0;
        if (!strncmp(p, "/*", 2)) {
            const char* end = strstr(p + 2, "*/");
            n = end ? (size_t)(end + 2 - p) : strlen(p);
        } else if (!strncmp(p, "//", 2) || *p == '#') {
            n = strcspn(p, "\n");
        }
        if (n) {
            memset(p, ' ', n);
            p += n;
        } else {
            p++;
        }
    }
    char name[64][64];
    int nname = 0, depth = 0;
    size_t stmt = 0, done = 0;
    char* o = out;
    for (size_t i = 0; i < len; i++) {
        if (code[i] == '{') {
            depth++;
        } else if (code[i] == '}' && depth && !--depth) {
            stmt = i + 1;
        }
        if (code[i] != ';' || depth) {
            continue;
        }
        const size_t start = stmt + strspn(code + stmt, " \t\r\n");
        stmt = i + 1;
        const char* eq = memchr(code + start, '=', i - start);
        if (!eq || memchr(code + start, '(', eq - (code + start))) {
            continue;
        }
        char word[64], last[64] = "";
        bool skip = false, reads = false;
        for (const char* p = code + start; p < code + i;) {
            if (!Glslp_WordChar(*p)) {
                p++;
                continue;
            }
            p = Glslp_Word(p, word);
            if (p <= eq) {
                skip |= !strcmp(word, "const") || !strcmp(word, "uniform");
                strcpy(last, word);
                continue;
            }
            reads |= Glslp_FindParam(word) >= 0;
            for (int k = 0; k < nname; k++) {
                reads |= !strcmp(name[k], word);
            }
        }
        if (skip || !reads || nname >= 64) {
            continue;
        }
        strcpy(name[nname++], last);
        memcpy(o, src + done, start - done);
        o += start - done;
        memcpy(o, "const ", 6);
        o += 6;
        done = start;
    }
    strcpy(o, src + done);
    free(code);
    free(src);
    return out;
}

// GLSL ES forbids global initialisers that read a uniform: turns each
// parameter of a "uniform <precision> float A, B;" into a constant
static char* Glslp_Const(GlslpPass* ps) {
    // at most GLSLP_PARAMS statements are rewritten, 32 names of < 192 each
    char* out = malloc(strlen(ps->body) * 3 + 64 + GLSLP_PARAMS * 32 * 192);
    free(ps->consts);
    ps->consts = malloc(GLSLP_PARAMS * sizeof(*ps->consts));
    ps->nconst = 0;
    if (!out || !ps->consts) {
        free(out);
        return NULL;
    }
    char* o = out;
    const char* from = ps->body;
    for (const char* u; (u = strstr(from, "uniform")) != NULL;) {
        char prec[64] = "", word[64];
        const char* p = Glslp_Word(u + 7, word);
        if (strcmp(word, "float")) {
            strcpy(prec, word);
            p = Glslp_Word(p, word);
        }
        char name[32][64];
        int id[32], n = 0, found = 0;
        bool end = false;
        while (!strcmp(word, "float") && n < 32) {
            p = Glslp_Word(p, name[n]);
            id[n] = Glslp_FindParam(name[n]);
            found += id[n] >= 0;
            n++;
            p += strspn(p, " \t\r\n");
            end = *p == ';';
            if (*p != ',') {
                break;
            }
            p++;
        }
        memcpy(o, from, u - from);
        o += u - from;
        if (!end || !found || ps->nconst + found > GLSLP_PARAMS) {
            memcpy(o, "uniform", 7);
            o += 7;
            from = u + 7;
            continue;
        }
        for (int i = 0; i < n; i++) {
            if (id[i] < 0) {
                o += sprintf(o, "uniform %s float %s; ", prec, name[i]);
                continue;
            }
            const float v = glslp.param[id[i]].value;
            o += sprintf(o, "const float %s = float(%.9g); ", name[i],
                         isfinite(v) ? v : 0.0);
            ps->consts[ps->nconst].id = (short)id[i];
            ps->consts[ps->nconst++].value = v;
        }
        from = p + 1;
    }
    strcpy(o, from);
    return Glslp_ConstGlobals(out);
}

static GLuint Glslp_Compile(
    GLenum kind, const char* aliases, const char* body, bool compat) {
    const bool vert = kind == GL_VERTEX_SHADER;
    const char* src[] = {
        glslp.header,
        vert ? "#define VERTEX\n#define PARAMETER_UNIFORM\n"
             : "#define FRAGMENT\n#define PARAMETER_UNIFORM\n",
        !compat ? ""
        : vert  ? "#define attribute in\n#define varying out\n"
                  "#define texture2D texture\n"
                : "#define varying in\n#define texture2D texture\n"
                  "#define gl_FragColor glslp_color\n"
                  "out vec4 glslp_color;\n",
        aliases,
        "#line 1\n",
        body,
    };
    const GLuint sh = glCreateShader(kind);
    glShaderSource(sh, 6, src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[400] = "";
        glGetShaderInfoLog(sh, sizeof(log), NULL, log);
        Glslp_Fail(vert ? "vertex shader" : "fragment shader", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static GLuint Glslp_Program(GlslpPass* ps, const char* aliases) {
    // plain, ES 1.00 words, constant parameters, both
    for (int attempt = 0; attempt < 4; attempt++) {
        const bool compat = attempt & 1;
        char* fixed = attempt & 2 ? Glslp_Const(ps) : NULL;
        const char* body = fixed ? fixed : ps->body;
        if (!(attempt & 2)) {
            ps->nconst = 0;
        }
        const GLuint vs =
            Glslp_Compile(GL_VERTEX_SHADER, aliases, body, compat);
        const GLuint fs =
            vs ? Glslp_Compile(GL_FRAGMENT_SHADER, aliases, body, compat) : 0;
        free(fixed);
        GLuint program = 0;
        if (fs) {
            program = glCreateProgram();
            glAttachShader(program, vs);
            glAttachShader(program, fs);
            glLinkProgram(program);
            GLint ok = 0;
            glGetProgramiv(program, GL_LINK_STATUS, &ok);
            if (!ok) {
                char log[400] = "";
                glGetProgramInfoLog(program, sizeof(log), NULL, log);
                Glslp_Fail("link", log);
                glDeleteProgram(program);
                program = 0;
            }
        }
        glDeleteShader(vs);
        glDeleteShader(fs);
        if (program) {
            return program;
        }
    }
    return 0;
}

// ---- uniforms and attributes of a pass

// "", "Orig", "PassN", "PassPrevN", "PrevN" or an alias, as seen by pass i
static int Glslp_Ref(int i, const char* name) {
    const int first = glslp.pass[i].first, k = i - first;
    const int orig = first ? first - 1 : GLSLP_SRC(0);
    if (!*name) {
        return i ? i - 1 : GLSLP_SRC(0);
    }
    if (!strcmp(name, "Orig")) {
        return orig;
    }
    const char* num = name;
    int kind = 0;
    if (!strncmp(name, "PassPrev", 8)) {
        num += 8, kind = 1;
    } else if (!strncmp(name, "Pass", 4)) {
        num += 4, kind = 2;
    } else if (!strncmp(name, "Prev", 4)) {
        num += 4, kind = 3;
    }
    if (kind == 3 && !*num) {
        return GLSLP_SRC(1);
    }
    if (kind && *num && strspn(num, "0123456789") == strlen(num)) {
        const int n = atoi(num);
        if (kind == 1 && n >= 1 && n <= k + 1) {
            return n <= k ? i - n : orig;
        }
        if (kind == 2 && n >= 1 && n <= k) {
            return first + n - 1;
        }
        if (kind == 3 && n >= 1 && n < GLSLP_HIST - 1) {
            return GLSLP_SRC(n + 1);
        }
    }
    for (int j = first; j < i; j++) {
        if (!strcmp(glslp.pass[j].alias, name)) {
            return j;
        }
    }
    return GLSLP_NONE;
}

static void Glslp_Unit(GlslpPass* ps, GLint loc, int ref) {
    int u = 0;
    while (u < ps->ntex && ps->tex[u] != ref) {
        u++;
    }
    if (u == ps->ntex) {
        if (u >= GLSLP_UNITS) {
            return;
        }
        ps->tex[ps->ntex++] = (short)ref;
    }
    glUniform1i(loc, u);
    if (ref < 0 && -ref > glslp.nhist) {
        glslp.nhist = -ref;
    }
}

// pass i got its program: what to set each frame, and its vertex array
static bool Glslp_Wire(int i) {
    static const float mvp[16] = {2,  0,  0, 0, 0,  2,  0, 0,
                                  0,  0, -1, 0, -1, -1, 0, 1};
    GlslpPass* ps = &glslp.pass[i];
    GLint n = 0;
    glGetProgramiv(ps->prog, GL_ACTIVE_UNIFORMS, &n);
    free(ps->bind);
    ps->bind = malloc((n + 1) * sizeof(*ps->bind));
    if (!ps->bind) {
        return Glslp_Fail("out of memory", ps->name);
    }
    ps->nbind = 0;
    ps->ntex = 1;
    ps->tex[0] = (short)Glslp_Ref(i, "");
    glUseProgram(ps->prog);
    for (int u = 0; u < n; u++) {
        char name[128];
        GLint size;
        GLenum type;
        glGetActiveUniform(
            ps->prog, u, sizeof(name), NULL, &size, &type, name);
        const GLint loc = glGetUniformLocation(ps->prog, name);
        if (loc < 0) {
            continue;
        }
        GlslpBind b = {loc, type, -1, 0};
        int lut = -1;
        for (int l = 0; l < glslp.nlut; l++) {
            if (glslp.lut[l].first == ps->first &&
                !strcmp(glslp.lut[l].name, name)) {
                lut = l;
            }
        }
        const int param = Glslp_FindParam(name);
        if (!strncmp(name, "Feedback", 8)) {
            return Glslp_Fail("feedback passes are not supported", ps->name);
        } else if (!strcmp(name, "MVPMatrix")) {
            if (type == GL_FLOAT_MAT4) {
                glUniformMatrix4fv(loc, 1, GL_FALSE, mvp);
            }
        } else if (!strcmp(name, "FrameDirection")) {
            if (type == GL_INT) {
                glUniform1i(loc, 1);
            } else if (type == GL_FLOAT) {
                glUniform1f(loc, 1);
            }
        } else if (!strcmp(name, "FrameCount")) {
            b.kind = GLSLP_B_FRAME;
        } else if (!strcmp(name, "OutputSize")) {
            b.kind = GLSLP_B_OUTPUT;
        } else if (!strcmp(name, "FinalViewportSize")) {
            b.kind = GLSLP_B_FINAL;
        } else if (param >= 0) {
            b.kind = GLSLP_B_PARAM;
            b.ref = (short)param;
        } else if (lut >= 0) {
            if (type == GL_SAMPLER_2D) {
                Glslp_Unit(ps, loc, GLSLP_LUT(lut));
            }
        } else {
            static const char* const suffix[] = {
                "TextureSize", "InputSize", "Texture"};
            for (int s = 0; s < 3; s++) {
                const int at = (int)strlen(name) - (int)strlen(suffix[s]);
                if (at < 0 || strcmp(name + at, suffix[s])) {
                    continue;
                }
                name[at] = 0;
                const int ref = Glslp_Ref(i, name);
                if (ref == GLSLP_NONE) {
                } else if (s < 2) {
                    b.kind = GLSLP_B_SIZE;
                    b.ref = (short)ref;
                    // a size alone must not make the history longer
                } else if (type == GL_SAMPLER_2D) {
                    Glslp_Unit(ps, loc, ref);
                }
                break;
            }
        }
        if (b.kind >= 0) {
            ps->bind[ps->nbind++] = b;
        }
    }

    if (!ps->vao) {
        glGenVertexArrays(1, &ps->vao);
    }
    glBindVertexArray(ps->vao);
    glBindBuffer(GL_ARRAY_BUFFER, glslp.vbo);
    glGetProgramiv(ps->prog, GL_ACTIVE_ATTRIBUTES, &n);
    for (int a = 0; a < n; a++) {
        char name[128];
        GLint size;
        GLenum type;
        glGetActiveAttrib(ps->prog, a, sizeof(name), NULL, &size, &type, name);
        const GLint loc = glGetAttribLocation(ps->prog, name);
        const size_t len = strlen(name);
        int at = -1; // floats into the vertex
        if (!strcmp(name, "VertexCoord")) {
            at = 0;
        } else if (len >= 8 && !strcmp(name + len - 8, "TexCoord")) {
            at = 4; // every picture has the same coordinates
        } else if (!SDL_strcasecmp(name, "COLOR")) {
            at = 8;
        }
        if (loc >= 0 && at >= 0) {
            glEnableVertexAttribArray(loc);
            glVertexAttribPointer(loc, 4, GL_FLOAT, GL_FALSE,
                                  12 * sizeof(float),
                                  (const void*)(at * sizeof(float)));
        }
    }
    return true;
}

static bool Glslp_Build(int i) {
    GlslpPass* ps = &glslp.pass[i];
    char aliases[GLSLP_PASSES * 80] = "";
    size_t n = 0;
    for (int j = ps->first;
         j < glslp.npass && glslp.pass[j].first == ps->first; j++) {
        if (*glslp.pass[j].alias) {
            n += snprintf(aliases + n, sizeof(aliases) - n,
                          "#define %s_ALIAS\n", glslp.pass[j].alias);
        }
    }
    const GLuint program = Glslp_Program(ps, aliases);
    if (!program) {
        char why[sizeof(glslp_error)];
        snprintf(why, sizeof(why), "%s", glslp_error);
        return Glslp_Fail(ps->name, why);
    }
    if (ps->prog) {
        glDeleteProgram(ps->prog);
        glDeleteVertexArrays(1, &ps->vao); // other attribute locations
        ps->vao = 0;
    }
    ps->prog = program;
    return Glslp_Wire(i);
}

// ---- loading

// filter and wrap of the bound texture, as its reader wants them
static void Glslp_Sampling(bool linear, bool mipmap, GLenum wrap) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
                    linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
        !mipmap  ? (linear ? GL_LINEAR : GL_NEAREST)
        : linear ? GL_LINEAR_MIPMAP_LINEAR
                 : GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
}

static bool Glslp_LoadLut(const GlslpCfg* c, const char* name) {
    const GlslpKey* k = Glslp_Find(c, name);
    char path[GLSLP_PATH], key[96];
    if (!k || glslp.nlut >= GLSLP_LUTS || strlen(name) >= 64) {
        return Glslp_Fail("texture without path, or over 16", name);
    }
    if (!Glslp_Join(path, k->from, k->val)) {
        return false;
    }
    SDL_Surface* s = SDL_LoadPNG(path);
    SDL_Surface* img = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32) : NULL;
    if (s) {
        SDL_DestroySurface(s);
    }
    if (!img || img->w > glslp.max_size || img->h > glslp.max_size) {
        if (img) {
            SDL_DestroySurface(img);
        }
        return Glslp_Fail("cannot load texture (PNG only)", path);
    }
    snprintf(glslp.lut[glslp.nlut].name, 64, "%s", name);
    glslp.lut[glslp.nlut].first = glslp.npass;
    glGenTextures(1, &glslp.lut[glslp.nlut].tex);
    glBindTexture(GL_TEXTURE_2D, glslp.lut[glslp.nlut].tex);
    glslp.nlut++;
    glPixelStorei(GL_UNPACK_ROW_LENGTH, img->pitch / 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, img->w, img->h, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, img->pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    SDL_DestroySurface(img);
    snprintf(key, sizeof(key), "%s_mipmap", name);
    const bool mipmap = Glslp_Bool(Glslp_Find(c, key), false);
    snprintf(key, sizeof(key), "%s_linear", name);
    const bool linear = Glslp_Bool(Glslp_Find(c, key), true);
    snprintf(key, sizeof(key), "%s_wrap_mode", name);
    Glslp_Sampling(linear, mipmap, Glslp_Wrap(Glslp_Find(c, key)));
    if (mipmap) {
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    return true;
}

static bool Glslp_Scale(const GlslpCfg* c, int n, GlslpPass* ps) {
    static const char* const type_name[] = {
        "source", "viewport", "absolute", "original"};
    const GlslpKey* both = Glslp_FindN(c, "scale_type", n);
    for (int a = 0; a < 2; a++) {
        const GlslpKey* t =
            both ? both
                 : Glslp_FindN(c, a ? "scale_type_y" : "scale_type_x", n);
        ps->scale[a] = 1;
        if (!t) {
            continue;
        }
        ps->scaled = true;
        ps->type[a] = -1;
        for (int i = 0; i < 4; i++) {
            if (!strcmp(t->val, type_name[i])) {
                ps->type[a] = i;
            }
        }
        const GlslpKey* v = Glslp_FindN(c, "scale", n);
        if (!v) {
            v = Glslp_FindN(c, a ? "scale_y" : "scale_x", n);
        }
        const double x = v ? SDL_strtod(v->val, NULL) : 1;
        if (ps->type[a] < 0 || !(x >= 0) ||
            x > (ps->type[a] == 2 ? 16384 : 64)) {
            return Glslp_Fail("bad scale type or size", t->val);
        }
        // no size given for "absolute": the input size
        if (ps->type[a] == 2 && !v) {
            ps->type[a] = 0;
        }
        ps->scale[a] = (float)x;
    }
    return true;
}

static bool Glslp_LoadPasses(const GlslpCfg* c, const char* path) {
    const GlslpKey* k = Glslp_Find(c, "shaders");
    const int count = k ? atoi(k->val) : 0;
    const int first = glslp.npass;
    if (count < 1 || count > GLSLP_PASSES - first) {
        return Glslp_Fail("no 'shaders' count, or over 32 passes", path);
    }
    for (const char* p = Glslp_Str(Glslp_Find(c, "textures")); *p;) {
        const size_t len = strcspn(p, ";");
        char name[64];
        snprintf(name, sizeof(name), "%.*s", (int)(len < 63 ? len : 63), p);
        if (len && !Glslp_LoadLut(c, name)) {
            return false;
        }
        p += len + (p[len] == ';');
    }
    for (int n = 0; n < count; n++) {
        GlslpPass* ps = &glslp.pass[glslp.npass++];
        char file[GLSLP_PATH];
        k = Glslp_FindN(c, "shader", n);
        if (!k) {
            return Glslp_Fail("a 'shaderN' is missing", path);
        }
        if (!Glslp_Join(file, k->from, k->val)) {
            return false;
        }
        const char* slash = strrchr(file, '/');
        snprintf(
            ps->name, sizeof(ps->name), "%.63s", slash ? slash + 1 : file);
        ps->first = first;
        ps->linear = Glslp_Bool(Glslp_FindN(c, "filter_linear", n), false);
        ps->mipmap = Glslp_Bool(Glslp_FindN(c, "mipmap_input", n), false);
        ps->fp = Glslp_Bool(Glslp_FindN(c, "float_framebuffer", n), false);
        ps->srgb = Glslp_Bool(Glslp_FindN(c, "srgb_framebuffer", n), false);
        ps->wrap = Glslp_Wrap(Glslp_FindN(c, "wrap_mode", n));
        ps->fmod = (unsigned)strtoul(
            Glslp_Str(Glslp_FindN(c, "frame_count_mod", n)), NULL, 0);
        const char* alias = Glslp_Str(Glslp_FindN(c, "alias", n));
        if (Glslp_Ident(alias) && strlen(alias) < sizeof(ps->alias)) {
            strcpy(ps->alias, alias);
        }
        if (!Glslp_Scale(c, n, ps)) {
            return false;
        }
        ps->body = Glslp_ReadFile(file);
        if (!ps->body || !Glslp_Prepare(ps->body)) {
            return false;
        }
    }
    for (int i = 0; i < glslp.nparam; i++) {
        k = Glslp_Find(c, glslp.param[i].id);
        if (k) {
            glslp.param[i].value = glslp.param[i].def =
                (float)SDL_strtod(k->val, NULL);
        }
    }
    for (int i = first; i < glslp.npass; i++) {
        if (!Glslp_Build(i)) {
            return false;
        }
    }
    return true;
}

static bool Glslp_LoadPreset(const char* path) {
    GlslpCfg* c = calloc(1, sizeof(*c));
    if (!c) {
        return Glslp_Fail("out of memory", path);
    }
    const bool ok = Glslp_Parse(c, path, 0) && Glslp_LoadPasses(c, path);
    for (int i = 0; i < c->nbuf; i++) {
        free(c->buf[i]);
    }
    free(c);
    return ok;
}

static void Glslp_Free(void) {
    for (int i = 0; i < GLSLP_PASSES; i++) {
        GlslpPass* ps = &glslp.pass[i];
        if (ps->prog) {
            glDeleteProgram(ps->prog);
        }
        if (ps->vao) {
            glDeleteVertexArrays(1, &ps->vao);
        }
        if (ps->fbo) {
            glDeleteFramebuffers(1, &ps->fbo);
            glDeleteTextures(1, &ps->out);
        }
        free(ps->body);
        free(ps->bind);
        free(ps->consts);
    }
    for (int i = 0; i < glslp.nlut; i++) {
        glDeleteTextures(1, &glslp.lut[i].tex);
    }
    if (glslp.hist[0]) {
        glDeleteFramebuffers(GLSLP_HIST, glslp.hist_fbo);
        glDeleteTextures(GLSLP_HIST, glslp.hist);
    }
    if (glslp.vbo) {
        glDeleteBuffers(1, &glslp.vbo);
    }
    memset(&glslp, 0, sizeof(glslp));
}

static bool Glslp_Init(void) {
    const char* lang = (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION);
    if (!lang) {
        return Glslp_Fail("no GL context", "");
    }
    glslp.es = strstr(lang, " ES ") != NULL;
    if (glslp.es) {
        const char* v = lang + strcspn(lang, "0123456789");
        const int n = (int)(SDL_strtod(v, NULL) * 100 + 0.5);
        snprintf(glslp.header, sizeof(glslp.header),
                 "#version %d es\n"
                 "#extension GL_EXT_shader_implicit_conversions : enable\n"
                 "precision highp float;\nprecision highp int;\n"
                 "precision highp sampler2D;\n"
                 "#define mediump highp\n#define lowp highp\n",
                 n >= 320 ? 320 : n >= 310 ? 310 : 300);
    } else {
        snprintf(glslp.header, sizeof(glslp.header),
                 "#version 330 core\n"
                 "#extension GL_ARB_shading_language_420pack : enable\n"
                 "#extension GL_ARB_arrays_of_arrays : enable\n");
    }
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &glslp.max_size);
    glslp.nhist = 1;
    // two quads of position, texture coordinate, colour: the first keeps row 0
    // at the top (into textures), the second is flipped (to the window)
    float v[8][12];
    for (int i = 0; i < 8; i++) {
        const float x = (float)(i & 1), y = (float)((i >> 1) & 1);
        const float q[12] = {x, i < 4 ? y : 1 - y, 0, 1, x, y, 0, 0,
                             1, 1, 1, 1};
        memcpy(v[i], q, sizeof(q));
    }
    glGenBuffers(1, &glslp.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, glslp.vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    return true;
}

static bool Glslp_Load(const char* path1, const char* path2) {
    GLint program, vao, buffer, unit, texture, row, align;
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    Glslp_Free();
    glslp_error[0] = 0;
    const bool ok = path1 && Glslp_Init() && Glslp_LoadPreset(path1) &&
                    (!path2 || !*path2 || Glslp_LoadPreset(path2));
    if (!ok) {
        Glslp_Free();
    }

    glUseProgram(program);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBindTexture(GL_TEXTURE_2D, texture);
    glActiveTexture(unit);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
    glPixelStorei(GL_UNPACK_ALIGNMENT, align);
    return ok;
}

// ---- drawing

// (re)makes a texture with its framebuffer; false when GL takes neither
static bool Glslp_Target(
    GLuint* tex, GLuint* fbo, int w, int h, GLenum format) {
    if (!*fbo) {
        glGenTextures(1, tex);
        glGenFramebuffers(1, fbo);
    }
    glBindTexture(GL_TEXTURE_2D, *tex);
    for (;;) {
        glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, GL_RGBA,
                     format == GL_RGBA16F ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE,
                     NULL);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, *fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, *tex, 0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) ==
            GL_FRAMEBUFFER_COMPLETE) {
            return true;
        }
        if (format == GL_RGBA8) {
            return false;
        }
        format = GL_RGBA8;
    }
}

static int Glslp_Size(const GlslpPass* ps, int a, int in, int view, int orig) {
    const int type = ps->scaled ? ps->type[a] : 0;
    const float s = ps->scaled ? ps->scale[a] : 1;
    double v = s;
    if (type != 2) {
        v *= type == 1 ? view : type == 3 ? orig : in;
    }
    return !(v >= 1)            ? 1
           : v > glslp.max_size ? glslp.max_size
                                : (int)v;
}

static bool Glslp_Resize(int gw, int gh, int dw, int dh) {
    if (gw == glslp.gw && gh == glslp.gh && dw == glslp.dw && dh == glslp.dh) {
        return true;
    }
    if (gw != glslp.gw || gh != glslp.gh) {
        const GlslpPass* reader = &glslp.pass[0];
        for (int i = 0; i < glslp.nhist; i++) {
            if (!Glslp_Target(
                    &glslp.hist[i], &glslp.hist_fbo[i], gw, gh, GL_RGBA8)) {
                return false;
            }
            Glslp_Sampling(reader->linear, reader->mipmap, reader->wrap);
        }
        glslp.filled = false;
    }
    int w = gw, h = gh;
    for (int i = 0; i < glslp.npass; i++) {
        GlslpPass* ps = &glslp.pass[i];
        const int orig_w = ps->first ? glslp.pass[ps->first - 1].w : gw;
        const int orig_h = ps->first ? glslp.pass[ps->first - 1].h : gh;
        w = Glslp_Size(ps, 0, w, dw, orig_w);
        h = Glslp_Size(ps, 1, h, dh, orig_h);
        const bool last = i == glslp.npass - 1;
        // the last pass draws to the window unless it asks for another size
        // or format
        if (last &&
            (!ps->scaled ||
             (ps->type[0] == 1 && ps->type[1] == 1 && ps->scale[0] == 1 &&
              ps->scale[1] == 1 && !ps->fp && !ps->srgb))) {
            ps->w = dw;
            ps->h = dh;
            continue;
        }
        ps->w = w;
        ps->h = h;
        if (!Glslp_Target(&ps->out, &ps->fbo, w, h,
                          ps->fp     ? GL_RGBA16F
                          : ps->srgb ? GL_SRGB8_ALPHA8
                                     : GL_RGBA8)) {
            return false;
        }
        const GlslpPass* reader = last ? NULL : &glslp.pass[i + 1];
        Glslp_Sampling(reader && reader->linear, reader && reader->mipmap,
                       reader ? reader->wrap : GL_CLAMP_TO_EDGE);
    }
    glslp.gw = gw;
    glslp.gh = gh;
    glslp.dw = dw;
    glslp.dh = dh;
    return true;
}

static void Glslp_Value(const GlslpBind* b, double v) {
    if (b->type == GL_FLOAT) {
        glUniform1f(b->loc, (float)v);
    } else if (b->type == GL_INT || b->type == GL_BOOL) {
        glUniform1i(b->loc, (int)v);
    } else if (b->type == GL_UNSIGNED_INT) {
        glUniform1ui(b->loc, (unsigned)v);
    }
}

static GLuint Glslp_Texture(int ref) {
    if (ref >= GLSLP_LUT(0)) {
        return glslp.lut[ref - GLSLP_LUT(0)].tex;
    }
    if (ref >= 0) {
        return glslp.pass[ref].out;
    }
    const int back = (-1 - ref) % glslp.nhist;
    return glslp.hist[(glslp.head + glslp.nhist - back) % glslp.nhist];
}

static void Glslp_Draw(int i, SDL_Rect d) {
    const GlslpPass* ps = &glslp.pass[i];
    for (int u = ps->ntex - 1; u >= 0; u--) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D, Glslp_Texture(ps->tex[u]));
    }
    if (ps->mipmap) {
        glGenerateMipmap(GL_TEXTURE_2D); // of the input, unit 0
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ps->fbo);
    if (ps->fbo) {
        static const float black[4] = {0, 0, 0, 1};
        glViewport(0, 0, ps->w, ps->h);
        glClearBufferfv(GL_COLOR, 0, black);
    } else {
        glViewport(d.x, d.y, d.w, d.h);
    }
    glUseProgram(ps->prog);
    for (int j = 0; j < ps->nbind; j++) {
        const GlslpBind* b = &ps->bind[j];
        if (b->kind == GLSLP_B_PARAM) {
            Glslp_Value(b, glslp.param[b->ref].value);
        } else if (b->kind == GLSLP_B_FRAME) {
            Glslp_Value(b, ps->fmod ? glslp.frame % ps->fmod : glslp.frame);
        } else if (b->type == GL_FLOAT_VEC2) {
            int w = d.w, h = d.h; // GLSLP_B_FINAL
            if (b->kind == GLSLP_B_OUTPUT) {
                w = ps->w, h = ps->h;
            } else if (b->kind == GLSLP_B_SIZE && b->ref >= 0) {
                w = glslp.pass[b->ref].w, h = glslp.pass[b->ref].h;
            } else if (b->kind == GLSLP_B_SIZE) {
                w = glslp.gw, h = glslp.gh;
            }
            glUniform2f(b->loc, (float)w, (float)h);
        }
    }
    glBindVertexArray(ps->vao);
    if (!glslp.es && ps->srgb && !ps->fp && ps->fbo) {
        glEnable(GL_FRAMEBUFFER_SRGB);
    }
    glDrawArrays(GL_TRIANGLE_STRIP, ps->fbo ? 0 : 4, 4);
    if (!glslp.es) {
        glDisable(GL_FRAMEBUFFER_SRGB);
    }
}

// a parameter that is compiled into a pass changed: compile that pass again
static void Glslp_Rebuild(void) {
    for (int i = 0; i < glslp.npass; i++) {
        GlslpPass* ps = &glslp.pass[i];
        for (int j = 0; j < ps->nconst; j++) {
            if (ps->consts[j].value == glslp.param[ps->consts[j].id].value) {
                continue;
            }
            GLint program, vao, buffer;
            glGetIntegerv(GL_CURRENT_PROGRAM, &program);
            glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
            glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
            if (!Glslp_Build(i)) {
                glslp.broken = true;
            }
            glUseProgram(program);
            glBindVertexArray(vao);
            glBindBuffer(GL_ARRAY_BUFFER, buffer);
            break;
        }
    }
}

// Same contract as Fx_Present. False when nothing was drawn.
static bool Glslp_Present(
    GLuint src_fbo, SDL_Rect s, int gw, int gh, SDL_Rect d) {
    if (!glslp.npass || glslp.broken || s.w <= 0 || s.h <= 0 || gw <= 0 ||
        gh <= 0 || d.w <= 0 || d.h <= 0 || gw > glslp.max_size ||
        gh > glslp.max_size) {
        return false;
    }
    Glslp_Rebuild();
    if (glslp.broken) {
        return false;
    }

    int units = 1;
    for (int i = 0; i < glslp.npass; i++) {
        units = glslp.pass[i].ntex > units ? glslp.pass[i].ntex : units;
    }
    static const GLenum caps[] = {
        GL_BLEND, GL_CULL_FACE, GL_DEPTH_TEST, GL_SCISSOR_TEST};
    GLboolean cap[4], mask[4];
    GLint program, vao, unit, vp[4], box[4], texture[GLSLP_UNITS];
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glGetIntegerv(GL_VIEWPORT, vp);
    glGetIntegerv(GL_SCISSOR_BOX, box);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    for (int u = 0; u < units; u++) {
        glActiveTexture(GL_TEXTURE0 + u);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture[u]);
    }
    for (int c = 0; c < 4; c++) {
        cap[c] = glIsEnabled(caps[c]);
        glDisable(caps[c]);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);

    const bool ok = Glslp_Resize(gw, gh, d.w, d.h);
    if (ok) {
        glslp.head = (glslp.head + 1) % glslp.nhist;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
        for (int i = 0; i < glslp.nhist; i++) {
            // the first frame fills the history
            if (i == glslp.head || !glslp.filled) {
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, glslp.hist_fbo[i]);
                glBlitFramebuffer(
                    s.x, s.y, s.x + s.w, s.y + s.h, 0, 0, gw, gh,
                    GL_COLOR_BUFFER_BIT,
                    s.w == gw && s.h == gh ? GL_NEAREST : GL_LINEAR);
            }
        }
        glslp.filled = true;
        for (int i = 0; i < glslp.npass; i++) {
            Glslp_Draw(i, d);
        }
        const GlslpPass* last = &glslp.pass[glslp.npass - 1];
        if (last->fbo) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, last->fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            glBlitFramebuffer(0, 0, last->w, last->h, d.x, d.y + d.h,
                              d.x + d.w, d.y, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        // many shaders write any alpha; the window stays opaque
        static const float opaque[4] = {0, 0, 0, 1};
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glEnable(GL_SCISSOR_TEST);
        glScissor(d.x, d.y, d.w, d.h);
        glClearBufferfv(GL_COLOR, 0, opaque);
        glScissor(box[0], box[1], box[2], box[3]);
        glslp.frame++;
    } else {
        Glslp_Fail("no framebuffer for this size", "");
        glslp.broken = true; // no retry every frame
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    for (int u = units - 1; u >= 0; u--) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D, texture[u]);
    }
    glActiveTexture(unit);
    for (int c = 0; c < 4; c++) {
        (cap[c] ? glEnable : glDisable)(caps[c]);
    }
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
    glUseProgram(program);
    glBindVertexArray(vao);
    return ok;
}

#endif
