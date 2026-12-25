// Retro screen shaders of Psyz_Shader. Only use via #include from sdl3_gl.c.
//
// This file is NOT under the MPL. Each block below has its own licence, given
// above it. The GPL text is in screen_shaders.GPL-3.txt next to this file.
// All blocks come from the libretro glsl-shaders project.
//
// The bodies have no #version: Init_CompileShader adds the prologue. They must
// be legal in GLSL ES 3.00 and in GLSL 3.30 core.
#ifndef SCREEN_SHADERS_H
#define SCREEN_SHADERS_H

#define FX_STR_(x) #x
#define FX_STR(x) FX_STR_(x)

// The Lanczos2 weights of 4 texels, for x in 0..1. The sines of the 4 kernels
// share a factor that the normalisation removes, and each kernel is multiplied
// by (x (1+x) (1-x) (2-x))^2: one sin, one cos and one division in all. No
// table: a 128-bit RGBA32F fetch is slower than a 64-bit one on Maxwell, and an
// RGBA16F table was further from the old picture.
#define FX_LANCZOS                                                             \
    "vec4 lanczos(float x) {\n"                                                \
    "    x = clamp(x, 1e-5, 1.0 - 1e-5);\n"                                    \
    "    float a = 1.570796326794 * x;\n"                                      \
    "    float s = sin(a);\n"                                                  \
    "    float c = cos(a);\n"                                                  \
    "    vec4 t = vec4(1.0 + x, x, 1.0 - x, 2.0 - x);\n"                       \
    "    vec4 p = t.yxxx * t.zzyy * t.wwwz;\n"                                 \
    "    vec4 w = vec4(-c, s, c, -s) * p * p;\n"                               \
    "    return w / dot(w, vec4(1.0));\n"                                      \
    "}\n"

// uv: 0..1 over the picture, v = 0 is its TOP row; u_src: the game picture at
// 1x; u_src_size: its size in game pixels; u_out_size: its size on the screen
// in window pixels
#define FX_HEAD                                                                \
    "in vec2 uv;\n"                                                            \
    "out vec4 o_color;\n"                                                      \
    "uniform sampler2D u_src;\n"                                               \
    "uniform vec2 u_src_size;\n"                                               \
    "uniform vec2 u_out_size;\n"

// a full screen triangle, uv (0, 0) at the top left of the viewport
static const char fx_vert[] = {
    "out vec2 uv;\n"
    "void main() {\n"
    "    uv = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    gl_Position = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);\n"
    "}\n"};

// Scanlines Sine Absolute Value, an ultra light scanline shader
// by RiskyJumps
// license: public domain
// libretro glsl-shaders, scanlines-sine-abs.glsl.
// Changed: ported to this head; the parameter defaults are constants.
static const char fx_scanlines[] = {
    FX_HEAD
    "#define freq 0.500000\n"
    "#define offset 0.000000\n"
    "#define pi 3.141592654\n"
    "#define amp 1.250000\n"
    "#define phase 0.500000\n"
    "#define lines_black 0.000000\n"
    "#define lines_white 1.000000\n"
    "void main() {\n"
    "    float omega = 2.0 * pi * freq;\n"
    "    float angle = uv.y * omega * u_src_size.y + phase;\n"
    "    vec3 color = texture(u_src, uv).xyz;\n"
    "    float lines = sin(angle);\n"
    "    lines *= amp;\n"
    "    lines += offset;\n"
    "    lines = abs(lines);\n"
    "    lines *= lines_white - lines_black;\n"
    "    lines += lines_black;\n"
    "    color *= lines;\n"
    "    o_color = vec4(color, 1.0);\n"
    "}\n"};

// lcd3x
// Author: Gigaherz
// License: Public domain
// libretro glsl-shaders, lcd3x.glsl.
// Changed: ported to this head; the parameter defaults are constants.
static const char fx_lcd[] = {
    FX_HEAD
    "#define brighten_scanlines 16.0\n"
    "#define brighten_lcd 4.0\n"
    "const vec3 offsets = vec3(3.141592654) *\n"
    "    vec3(1.0 / 2.0, 1.0 / 2.0 - 2.0 / 3.0, 1.0 / 2.0 - 4.0 / 3.0);\n"
    "void main() {\n"
    "    vec2 omega = vec2(3.141592654) * vec2(2.0) * u_src_size;\n"
    "    vec3 res = texture(u_src, uv).xyz;\n"
    "    vec2 angle = uv * omega;\n"
    "    float yfactor = (brighten_scanlines + sin(angle.y)) /\n"
    "                    (brighten_scanlines + 1.0);\n"
    "    vec3 xfactors = (brighten_lcd + sin(angle.x + offsets)) /\n"
    "                    (brighten_lcd + 1.0);\n"
    "    vec3 color = yfactor * xfactors * res;\n"
    "    o_color = vec4(color, 1.0);\n"
    "}\n"};

// zfast_crt_standard - A simple, fast CRT shader.
//
// Copyright (C) 2017 Greg Hogan (SoltanGris42)
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 2 of the License, or (at your option)
// any later version.
//
// libretro glsl-shaders, zfast_crt.glsl.
// Changed: ported to this head; the parameter defaults are constants, the
// vertex stage work is in the fragment shader, FINEMASK only.
static const char fx_zfast[] = {
    FX_HEAD
    "#define BLURSCALEX 0.30\n"
    "#define LOWLUMSCAN 6.0\n"
    "#define HILUMSCAN 8.0\n"
    "#define BRIGHTBOOST 1.25\n"
    "#define MASK_DARK 0.25\n"
    "#define MASK_FADE 0.8\n"
    "void main() {\n"
    "    vec2 tc = uv * 1.0001;\n"
    "    float maskFade = 0.3333 * MASK_FADE;\n"
    "    vec2 invDims = 1.0 / u_src_size;\n"
    // This is just like "Quilez Scaling" but sharper
    "    vec2 p = tc * u_src_size;\n"
    "    vec2 i = floor(p) + 0.50;\n"
    "    vec2 f = p - i;\n"
    "    p = (i + 4.0 * f * f * f) * invDims;\n"
    "    p.x = mix(p.x, tc.x, BLURSCALEX);\n"
    "    float Y = f.y * f.y;\n"
    "    float YY = Y * Y;\n"
    "    float whichmask = floor(tc.x * u_out_size.x) * -0.5;\n"
    "    float mask = 1.0 + float(fract(whichmask) < 0.5) * -MASK_DARK;\n"
    "    vec3 colour = texture(u_src, p).rgb;\n"
    "    float scanLineWeight = (BRIGHTBOOST - LOWLUMSCAN * (Y - 2.05 * YY));\n"
    "    float scanLineWeightB = 1.0 - HILUMSCAN * (YY - 2.8 * YY * Y);\n"
    "    o_color = vec4(colour * mix(scanLineWeight * mask, scanLineWeightB,\n"
    "                                dot(colour, vec3(maskFade))), 1.0);\n"
    "}\n"};

// CRT Shader by EasyMode
// License: GPL
// (the source gives no copyright line and no further notice)
// No version is given, so any published version may be used (GPL v2 section 9,
// GPL v3 section 14); used here under GPL-3.0-or-later.
//
// libretro glsl-shaders, crt-easymode.glsl.
// Changed: ported to this head; the parameter defaults are constants, Lanczos
// only, no scan line cut-off by height (400, the picture is 240 high).
// Changed for speed, same picture: the horizontal filter is a pass of its own
// (fx_easymode_h, out_w x src_h) and its Lanczos weights have no divisions per
// kernel; the dilation and the input gamma of these defaults are c * c.
// half-circle s-curve on the distance: sharper interpolation
#define FX_EASYMODE_CURVE                                                      \
    "float curve_distance(float x, float sharp) {\n"                           \
    "    float x_step = step(0.5, x);\n"                                       \
    "    float curve = 0.5 - sqrt(0.25 - (x - x_step) * (x - x_step)) *\n"     \
    "                            sign(0.5 - x);\n"                             \
    "    return mix(x, curve, sharp);\n"                                       \
    "}\n"

// the whole shader in one pass, for drivers without float render targets
static const char fx_easymode_plain[] = {
    FX_HEAD
    "#define SHARPNESS_H 0.5\n"
    "#define SHARPNESS_V 1.0\n"
    "#define MASK_STRENGTH 0.3\n"
    "#define MASK_DOT_WIDTH 1.0\n"
    "#define MASK_DOT_HEIGHT 1.0\n"
    "#define MASK_STAGGER 0.0\n"
    "#define MASK_SIZE 1.0\n"
    "#define SCANLINE_STRENGTH 1.0\n"
    "#define SCANLINE_BEAM_WIDTH_MIN 1.5\n"
    "#define SCANLINE_BEAM_WIDTH_MAX 1.5\n"
    "#define SCANLINE_BRIGHT_MIN 0.35\n"
    "#define SCANLINE_BRIGHT_MAX 0.65\n"
    "#define GAMMA_INPUT 2.0\n"
    "#define GAMMA_OUTPUT 1.8\n"
    "#define BRIGHT_BOOST 1.2\n"
    "#define DILATION 1.0\n"
    "#define FIX(c) max(abs(c), 1e-5)\n"
    "#define PI 3.141592653589\n"
    "#define TEX2D(c) dilate(texture(u_src, c))\n"
    "vec4 dilate(vec4 col) {\n"
    "    vec4 x = mix(vec4(1.0), col, DILATION);\n"
    "    return col * x;\n"
    "}\n"
    // half-circle s-curve on the distance: sharper interpolation
    "float curve_distance(float x, float sharp) {\n"
    "    float x_step = step(0.5, x);\n"
    "    float curve = 0.5 - sqrt(0.25 - (x - x_step) * (x - x_step)) *\n"
    "                            sign(0.5 - x);\n"
    "    return mix(x, curve, sharp);\n"
    "}\n"
    "mat4 get_color_matrix(vec2 co, vec2 dx) {\n"
    "    return mat4(TEX2D(co - dx), TEX2D(co), TEX2D(co + dx),\n"
    "                TEX2D(co + 2.0 * dx));\n"
    "}\n"
    "vec3 filter_lanczos(vec4 coeffs, mat4 color_matrix) {\n"
    "    vec4 col = color_matrix * coeffs;\n"
    "    vec4 sample_min = min(color_matrix[1], color_matrix[2]);\n"
    "    vec4 sample_max = max(color_matrix[1], color_matrix[2]);\n"
    "    col = clamp(col, sample_min, sample_max);\n"
    "    return col.rgb;\n"
    "}\n"
    "void main() {\n"
    "    vec2 dx = vec2(1.0 / u_src_size.x, 0.0);\n"
    "    vec2 dy = vec2(0.0, 1.0 / u_src_size.y);\n"
    "    vec2 pix_co = uv * u_src_size - vec2(0.5, 0.5);\n"
    "    vec2 tex_co = (floor(pix_co) + vec2(0.5, 0.5)) / u_src_size;\n"
    "    vec2 dist = fract(pix_co);\n"
    "    float curve_x = curve_distance(dist.x, SHARPNESS_H * SHARPNESS_H);\n"
    "    vec4 coeffs = PI * vec4(1.0 + curve_x, curve_x, 1.0 - curve_x,\n"
    "                            2.0 - curve_x);\n"
    "    coeffs = FIX(coeffs);\n"
    "    coeffs = 2.0 * sin(coeffs) * sin(coeffs * 0.5) / (coeffs * coeffs);\n"
    "    coeffs /= dot(coeffs, vec4(1.0));\n"
    "    vec3 col = filter_lanczos(coeffs, get_color_matrix(tex_co, dx));\n"
    "    vec3 col2 = filter_lanczos(coeffs, get_color_matrix(tex_co + dy, dx));\n"
    "    col = mix(col, col2, curve_distance(dist.y, SHARPNESS_V));\n"
    "    col = pow(col, vec3(GAMMA_INPUT / (DILATION + 1.0)));\n"
    "    float luma = dot(vec3(0.2126, 0.7152, 0.0722), col);\n"
    "    float bright = (max(col.r, max(col.g, col.b)) + luma) * 0.5;\n"
    "    float scan_bright = clamp(bright, SCANLINE_BRIGHT_MIN,\n"
    "                              SCANLINE_BRIGHT_MAX);\n"
    "    float scan_beam = clamp(bright * SCANLINE_BEAM_WIDTH_MAX,\n"
    "                            SCANLINE_BEAM_WIDTH_MIN,\n"
    "                            SCANLINE_BEAM_WIDTH_MAX);\n"
    "    float scan_weight = 1.0 -\n"
    "        pow(cos(uv.y * 2.0 * PI * u_src_size.y) * 0.5 + 0.5, scan_beam) *\n"
    "        SCANLINE_STRENGTH;\n"
    "    float mask = 1.0 - MASK_STRENGTH;\n"
    "    vec2 mod_fac = floor(uv * u_out_size /\n"
    "                         vec2(MASK_SIZE, MASK_DOT_HEIGHT * MASK_SIZE));\n"
    "    int dot_no = int(mod((mod_fac.x + mod(mod_fac.y, 2.0) * MASK_STAGGER) /\n"
    "                             MASK_DOT_WIDTH, 3.0));\n"
    "    vec3 mask_weight;\n"
    "    if (dot_no == 0) mask_weight = vec3(1.0, mask, mask);\n"
    "    else if (dot_no == 1) mask_weight = vec3(mask, 1.0, mask);\n"
    "    else mask_weight = vec3(mask, mask, 1.0);\n"
    "    col2 = col.rgb;\n"
    "    col *= vec3(scan_weight);\n"
    "    col = mix(col, col2, scan_bright);\n"
    "    col *= mask_weight;\n"
    "    col = pow(col, vec3(1.0 / GAMMA_OUTPUT));\n"
    "    o_color = vec4(col * BRIGHT_BOOST, 1.0);\n"
    "}\n"};

static const char fx_easymode_h[] = {
    FX_HEAD
    FX_LANCZOS
    "#define SHARPNESS_H 0.5\n"
    FX_EASYMODE_CURVE
    "void main() {\n"
    "    float pix_x = uv.x * u_src_size.x - 0.5;\n"
    "    vec2 co = vec2((floor(pix_x) + 0.5) / u_src_size.x,\n"
    "                   gl_FragCoord.y / u_src_size.y);\n"
    "    vec4 coeffs = lanczos(\n"
    "        curve_distance(fract(pix_x), SHARPNESS_H * SHARPNESS_H));\n"
    "    mat4x3 m = mat4x3(\n"
    "        textureOffset(u_src, co, ivec2(-1, 0)).rgb,\n"
    "        texture(u_src, co).rgb,\n"
    "        textureOffset(u_src, co, ivec2(1, 0)).rgb,\n"
    "        textureOffset(u_src, co, ivec2(2, 0)).rgb);\n"
    "    m = matrixCompMult(m, m);\n"
    "    o_color = vec4(clamp(m * coeffs, min(m[1], m[2]), max(m[1], m[2])),\n"
    "                   1.0);\n"
    "}\n"};

// u_src: the picture of fx_easymode_h
static const char fx_easymode[] = {
    FX_HEAD
    "#define SHARPNESS_V 1.0\n"
    "#define MASK_STRENGTH 0.3\n"
    "#define MASK_DOT_WIDTH 1.0\n"
    "#define MASK_DOT_HEIGHT 1.0\n"
    "#define MASK_STAGGER 0.0\n"
    "#define MASK_SIZE 1.0\n"
    "#define SCANLINE_STRENGTH 1.0\n"
    "#define SCANLINE_BEAM_WIDTH_MIN 1.5\n"
    "#define SCANLINE_BEAM_WIDTH_MAX 1.5\n"
    "#define SCANLINE_BRIGHT_MIN 0.35\n"
    "#define SCANLINE_BRIGHT_MAX 0.65\n"
    "#define GAMMA_OUTPUT 1.8\n"
    "#define BRIGHT_BOOST 1.2\n"
    "#define PI 3.141592653589\n"
    FX_EASYMODE_CURVE
    "void main() {\n"
    "    float pix_y = uv.y * u_src_size.y - 0.5;\n"
    "    vec2 co = vec2(uv.x, (floor(pix_y) + 0.5) / u_src_size.y);\n"
    "    vec3 col = mix(texture(u_src, co).rgb,\n"
    "                   textureOffset(u_src, co, ivec2(0, 1)).rgb,\n"
    "                   curve_distance(fract(pix_y), SHARPNESS_V));\n"
    "    float luma = dot(vec3(0.2126, 0.7152, 0.0722), col);\n"
    "    float bright = (max(col.r, max(col.g, col.b)) + luma) * 0.5;\n"
    "    float scan_bright = clamp(bright, SCANLINE_BRIGHT_MIN,\n"
    "                              SCANLINE_BRIGHT_MAX);\n"
    "    float scan_beam = clamp(bright * SCANLINE_BEAM_WIDTH_MAX,\n"
    "                            SCANLINE_BEAM_WIDTH_MIN,\n"
    "                            SCANLINE_BEAM_WIDTH_MAX);\n"
    "    float scan_weight = 1.0 -\n"
    "        pow(cos(uv.y * 2.0 * PI * u_src_size.y) * 0.5 + 0.5, scan_beam) *\n"
    "        SCANLINE_STRENGTH;\n"
    "    float mask = 1.0 - MASK_STRENGTH;\n"
    "    vec2 mod_fac = floor(uv * u_out_size /\n"
    "                         vec2(MASK_SIZE, MASK_DOT_HEIGHT * MASK_SIZE));\n"
    "    int dot_no = int(mod((mod_fac.x + mod(mod_fac.y, 2.0) * MASK_STAGGER) /\n"
    "                             MASK_DOT_WIDTH, 3.0));\n"
    "    vec3 mask_weight;\n"
    "    if (dot_no == 0) mask_weight = vec3(1.0, mask, mask);\n"
    "    else if (dot_no == 1) mask_weight = vec3(mask, 1.0, mask);\n"
    "    else mask_weight = vec3(mask, mask, 1.0);\n"
    "    vec3 col2 = col;\n"
    "    col *= vec3(scan_weight);\n"
    "    col = mix(col, col2, scan_bright);\n"
    "    col *= mask_weight;\n"
    "    col = pow(col, vec3(1.0 / GAMMA_OUTPUT));\n"
    "    o_color = vec4(col * BRIGHT_BOOST, 1.0);\n"
    "}\n"};

// CRT-interlaced
//
// Copyright (C) 2010-2012 cgwg, Themaister and DOLLS
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 2 of the License, or (at your option)
// any later version.
//
// (cgwg gave their consent to have the original version of this shader
// distributed under the GPL in this message:
//
//     http://board.byuu.org/viewtopic.php?p=26075#p26075
//
//     "Feel free to distribute my shaders under the GPL. After all, the
//     barrel distortion code was taken from the Curvature shader, which is
//     under the GPL."
// )
// This shader variant is pre-configured with screen curvature
//
// libretro glsl-shaders, crt-geom.glsl.
// Changed: ported to this head; the parameter defaults are constants (tilt 0
// folded, no interlace, saturation 1, overscan 100 and the unused paths left
// out); the aspect follows the picture on screen, not a fixed 4:3. The radius
// R is 2 / u_curve; u_curve 0 takes the flat (CURVATURE off) path.
// Changed for speed, same picture: the input gamma is a pass over the source
// (fx_geom_lin), the curvature is a pass done once per output size and curve
// (fx_geom_warp), the Lanczos weights have no divisions per kernel (lanczos())
// and the beam profile (the sum of its 3 samples) is a table. No texture is
// 128 bits wide: RGBA16F source, RG32F curvature, R16F beam.
#define FX_GEOM_COMMON                                                         \
    "uniform float u_curve;\n"                                                 \
    "#define d 1.6\n"                                                          \
    "#define R (2.0 / u_curve)\n"                                              \
    "#define aspect vec2(1.0, u_out_size.y / u_out_size.x)\n"                  \
    "#define FIX(c) max(abs(c), 1e-5)\n"                                       \
    /* sin and cos of the tilt 0, plus the 0.001 of the original */            \
    "const vec2 sinangle = vec2(0.001);\n"                                     \
    "const vec2 cosangle = vec2(1.001);\n"                                     \
    "float intersect(vec2 xy) {\n"                                             \
    "    float A = dot(xy, xy) + d * d;\n"                                     \
    "    float B = 2.0 * (R * (dot(xy, sinangle) -\n"                          \
    "                          d * cosangle.x * cosangle.y) - d * d);\n"       \
    "    float C = d * d + 2.0 * R * d * cosangle.x * cosangle.y;\n"           \
    "    return (-B - sqrt(B * B - 4.0 * A * C)) / (2.0 * A);\n"               \
    "}\n"                                                                      \
    "vec2 bkwtrans(vec2 xy) {\n"                                               \
    "    float c = intersect(xy);\n"                                           \
    "    vec2 pt = vec2(c) * xy;\n"                                            \
    "    pt -= vec2(-R) * sinangle;\n"                                         \
    "    pt /= vec2(R);\n"                                                     \
    "    vec2 tang = sinangle / cosangle;\n"                                   \
    "    vec2 poc = pt / cosangle;\n"                                          \
    "    float A = dot(tang, tang) + 1.0;\n"                                   \
    "    float B = -2.0 * dot(poc, tang);\n"                                   \
    "    float C = dot(poc, poc) - 1.0;\n"                                     \
    "    float a = (-B + sqrt(B * B - 4.0 * A * C)) / (2.0 * A);\n"            \
    "    vec2 q = (pt - a * sinangle) / cosangle;\n"                           \
    "    float r = FIX(R * acos(a));\n"                                        \
    "    return q * r / sin(r / R);\n"                                         \
    "}\n"

static const char fx_geom_vert[] = {
    "out vec2 uv;\n"
    "out vec3 stretch;\n"
    "uniform vec2 u_out_size;\n"
    FX_GEOM_COMMON
    "vec2 fwtrans(vec2 q) {\n"
    "    float r = FIX(sqrt(dot(q, q)));\n"
    "    q *= sin(r / R) / r;\n"
    "    float x = 1.0 - cos(r / R);\n"
    "    float D = d / R + x * cosangle.x * cosangle.y + dot(q, sinangle);\n"
    "    return d * (q * cosangle - x * sinangle) / D;\n"
    "}\n"
    "vec3 maxscale() {\n"
    "    vec2 c = bkwtrans(-R * sinangle /\n"
    "                      (1.0 + R / d * cosangle.x * cosangle.y));\n"
    "    vec2 a = vec2(0.5, 0.5) * aspect;\n"
    "    vec2 lo = vec2(fwtrans(vec2(-a.x, c.y)).x,\n"
    "                   fwtrans(vec2(c.x, -a.y)).y) / aspect;\n"
    "    vec2 hi = vec2(fwtrans(vec2(+a.x, c.y)).x,\n"
    "                   fwtrans(vec2(c.x, +a.y)).y) / aspect;\n"
    "    return vec3((hi + lo) * aspect * 0.5,\n"
    "                max(hi.x - lo.x, hi.y - lo.y));\n"
    "}\n"
    "void main() {\n"
    "    uv = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
    "    gl_Position = vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);\n"
    "    stretch = u_curve > 0.0 ? maxscale() : vec3(0.0);\n"
    "}\n"};

#define FX_BEAM_N 128
// the beam of a scanline by the distance y from its centre and its colour,
// both 0..1; f = src_h / out_h, the step of the 3x oversampling. The other
// scanline of a pixel reads the same table at 1 - y.
static void fx_beam_table(float* t, float f) {
    for (int j = 0; j < FX_BEAM_N; j++) {
        const float col = (float)j / (FX_BEAM_N - 1);
        const float wid = 2.0f + 2.0f * SDL_powf(col, 4.0f);
        const float at_half = SDL_powf(0.5f * wid, -0.5f);
        for (int i = 0; i < FX_BEAM_N; i++) {
            const float y = (float)i / (FX_BEAM_N - 1);
            const float at[3] = {y, y + f / 3.0f, SDL_fabsf(y - f / 3.0f)};
            float sum = 0.0f;
            for (int k = 0; k < 3; k++) {
                sum += SDL_expf(-SDL_powf(at[k] / 0.3f * at_half, wid));
            }
            *t++ = sum * (1.4f / 3.0f) / (0.6f + 0.2f * wid);
        }
    }
}

// the whole shader in one pass, for drivers without float render targets
static const char fx_geom_plain[] = {
    FX_HEAD
    "in vec3 stretch;\n"
    FX_GEOM_COMMON
    "#define CRTgamma 2.4\n"
    "#define monitorgamma 2.2\n"
    "#define cornersize 0.03\n"
    "#define cornersmooth 1000.0\n"
    "#define DOTMASK 0.3\n"
    "#define scanline_weight 0.3\n"
    "#define lum 0.0\n"
    "#define PI 3.141592653589\n"
    // interpolation in linear gamma
    "#define TEX2D(c) pow(texture(u_src, (c)), vec4(CRTgamma))\n"
    "vec2 transform(vec2 coord) {\n"
    "    if (u_curve <= 0.0) return coord;\n"
    "    coord = (coord - vec2(0.5)) * aspect * stretch.z + stretch.xy;\n"
    "    return bkwtrans(coord) / aspect + vec2(0.5);\n"
    "}\n"
    "float corner(vec2 coord) {\n"
    "    coord = min(coord, vec2(1.0) - coord) * aspect;\n"
    "    vec2 cdist = vec2(cornersize);\n"
    "    coord = (cdist - min(coord, cdist));\n"
    "    float dist = sqrt(dot(coord, coord));\n"
    "    return clamp((cdist.x - dist) * cornersmooth, 0.0, 1.0) * 1.0001;\n"
    "}\n"
    // the influence of a scanline at this distance from its centre
    "vec4 scanlineWeights(float dist, vec4 color) {\n"
    "    vec4 wid = 2.0 + 2.0 * pow(color, vec4(4.0));\n"
    "    vec4 weights = vec4(dist / scanline_weight);\n"
    "    return (lum + 1.4) * exp(-pow(weights * inversesqrt(0.5 * wid), wid)) /\n"
    "           (0.6 + 0.2 * wid);\n"
    "}\n"
    "void main() {\n"
    "    vec2 one = 1.0 / u_src_size;\n"
    "    float mod_factor = uv.x * u_out_size.x;\n"
    "    vec2 xy = transform(uv * 1.0001);\n"
    "    float cval = corner(xy);\n"
    "    vec2 ratio_scale = xy * u_src_size - vec2(0.5);\n"
    "    float filter_ = u_src_size.y / u_out_size.y;\n"
    "    vec2 uv_ratio = fract(ratio_scale);\n"
    // snap to the centre of the underlying texel
    "    xy = (floor(ratio_scale) + vec2(0.5)) / u_src_size;\n"
    // Lanczos2 kernel over the texels of a scanline
    "    vec4 coeffs = PI * vec4(1.0 + uv_ratio.x, uv_ratio.x,\n"
    "                            1.0 - uv_ratio.x, 2.0 - uv_ratio.x);\n"
    "    coeffs = FIX(coeffs);\n"
    "    coeffs = 2.0 * sin(coeffs) * sin(coeffs / 2.0) / (coeffs * coeffs);\n"
    "    coeffs /= dot(coeffs, vec4(1.0));\n"
    "    vec4 col = clamp(mat4(\n"
    "        TEX2D(xy + vec2(-one.x, 0.0)),\n"
    "        TEX2D(xy),\n"
    "        TEX2D(xy + vec2(one.x, 0.0)),\n"
    "        TEX2D(xy + vec2(2.0 * one.x, 0.0))) * coeffs, 0.0, 1.0);\n"
    "    vec4 col2 = clamp(mat4(\n"
    "        TEX2D(xy + vec2(-one.x, one.y)),\n"
    "        TEX2D(xy + vec2(0.0, one.y)),\n"
    "        TEX2D(xy + one),\n"
    "        TEX2D(xy + vec2(2.0 * one.x, one.y))) * coeffs, 0.0, 1.0);\n"
    "    vec4 weights = scanlineWeights(uv_ratio.y, col);\n"
    "    vec4 weights2 = scanlineWeights(1.0 - uv_ratio.y, col2);\n"
    // 3x oversampling of the beam profile
    "    uv_ratio.y = uv_ratio.y + 1.0 / 3.0 * filter_;\n"
    "    weights = (weights + scanlineWeights(uv_ratio.y, col)) / 3.0;\n"
    "    weights2 = (weights2 +\n"
    "                scanlineWeights(abs(1.0 - uv_ratio.y), col2)) / 3.0;\n"
    "    uv_ratio.y = uv_ratio.y - 2.0 / 3.0 * filter_;\n"
    "    weights = weights + scanlineWeights(abs(uv_ratio.y), col) / 3.0;\n"
    "    weights2 = weights2 +\n"
    "               scanlineWeights(abs(1.0 - uv_ratio.y), col2) / 3.0;\n"
    "    vec3 mul_res = (col * weights + col2 * weights2).rgb * vec3(cval);\n"
    // dot mask: output pixels alternate green and magenta
    "    vec3 dotMaskWeights = mix(\n"
    "        vec3(1.0, 1.0 - DOTMASK, 1.0),\n"
    "        vec3(1.0 - DOTMASK, 1.0, 1.0 - DOTMASK),\n"
    "        floor(mod(mod_factor, 2.0)));\n"
    "    mul_res *= dotMaskWeights;\n"
    "    mul_res = pow(mul_res, vec3(1.0 / monitorgamma));\n"
    "    o_color = vec4(mul_res, 1.0);\n"
    "}\n"};

// interpolation in linear gamma: the source once per texel, for fx_geom
static const char fx_geom_lin[] = {
    FX_HEAD
    "#define CRTgamma 2.4\n"
    "void main() {\n"
    "    vec3 c = texelFetch(u_src, ivec2(gl_FragCoord.xy), 0).rgb;\n"
    "    o_color = vec4(pow(c, vec3(CRTgamma)), 1.0);\n"
    "}\n"};

// where in the picture each output pixel looks; after fx_geom_vert
static const char fx_geom_warp[] = {
    FX_HEAD
    "in vec3 stretch;\n"
    FX_GEOM_COMMON
    "vec2 transform(vec2 coord) {\n"
    "    if (u_curve <= 0.0) return coord;\n"
    "    coord = (coord - vec2(0.5)) * aspect * stretch.z + stretch.xy;\n"
    "    return bkwtrans(coord) / aspect + vec2(0.5);\n"
    "}\n"
    "void main() {\n"
    "    o_color = vec4(transform(uv * 1.0001), 0.0, 1.0);\n"
    "}\n"};

// u_src: the picture of fx_geom_lin; u_warp: the one of fx_geom_warp
static const char fx_geom[] = {
    FX_HEAD
    FX_LANCZOS
    "uniform sampler2D u_warp;\n"
    "#define aspect vec2(1.0, u_out_size.y / u_out_size.x)\n"
    "#define monitorgamma 2.2\n"
    "#define cornersize 0.03\n"
    "#define cornersmooth 1000.0\n"
    "#define DOTMASK 0.3\n"
    "float corner(vec2 coord) {\n"
    "    coord = min(coord, vec2(1.0) - coord) * aspect;\n"
    "    vec2 cdist = vec2(cornersize);\n"
    "    coord = (cdist - min(coord, cdist));\n"
    "    float dist = sqrt(dot(coord, coord));\n"
    "    return clamp((cdist.x - dist) * cornersmooth, 0.0, 1.0) * 1.0001;\n"
    "}\n"
    "uniform sampler2D u_beam;\n"
    "vec3 beam(float y, vec3 col) {\n"
    "    float n = float(" FX_STR(FX_BEAM_N) ");\n"
    "    vec3 v = (col * (n - 1.0) + 0.5) / n;\n"
    "    float x = (y * (n - 1.0) + 0.5) / n;\n"
    "    return vec3(texture(u_beam, vec2(x, v.r)).r,\n"
    "                texture(u_beam, vec2(x, v.g)).r,\n"
    "                texture(u_beam, vec2(x, v.b)).r);\n"
    "}\n"
    "void main() {\n"
    "    vec2 one = 1.0 / u_src_size;\n"
    "    float mod_factor = uv.x * u_out_size.x;\n"
    "    vec2 xy = texture(u_warp, vec2(uv.x, 1.0 - uv.y)).xy;\n"
    "    float cval = corner(xy);\n"
    "    vec2 ratio_scale = xy * u_src_size - vec2(0.5);\n"
    "    vec2 uv_ratio = fract(ratio_scale);\n"
    // snap to the centre of the underlying texel
    "    xy = (floor(ratio_scale) + vec2(0.5)) / u_src_size;\n"
    // Lanczos2 kernel over the texels of a scanline
    "    vec4 coeffs = lanczos(uv_ratio.x);\n"
    "    vec3 col = clamp(mat4x3(\n"
    "        textureOffset(u_src, xy, ivec2(-1, 0)).rgb,\n"
    "        texture(u_src, xy).rgb,\n"
    "        textureOffset(u_src, xy, ivec2(1, 0)).rgb,\n"
    "        textureOffset(u_src, xy, ivec2(2, 0)).rgb) * coeffs, 0.0, 1.0);\n"
    "    xy.y += one.y;\n"
    "    vec3 col2 = clamp(mat4x3(\n"
    "        textureOffset(u_src, xy, ivec2(-1, 0)).rgb,\n"
    "        texture(u_src, xy).rgb,\n"
    "        textureOffset(u_src, xy, ivec2(1, 0)).rgb,\n"
    "        textureOffset(u_src, xy, ivec2(2, 0)).rgb) * coeffs, 0.0, 1.0);\n"
    "    vec3 weights = beam(uv_ratio.y, col);\n"
    "    vec3 weights2 = beam(1.0 - uv_ratio.y, col2);\n"
    "    vec3 mul_res = (col * weights + col2 * weights2) * cval;\n"
    // dot mask: output pixels alternate green and magenta
    "    vec3 dotMaskWeights = mix(\n"
    "        vec3(1.0, 1.0 - DOTMASK, 1.0),\n"
    "        vec3(1.0 - DOTMASK, 1.0, 1.0 - DOTMASK),\n"
    "        floor(mod(mod_factor, 2.0)));\n"
    "    mul_res *= dotMaskWeights;\n"
    "    mul_res = pow(mul_res, vec3(1.0 / monitorgamma));\n"
    "    o_color = vec4(mul_res, 1.0);\n"
    "}\n"};

// the flat HD pictures of the output size, bent as fx_geom bends the picture;
// after fx_vert. u_box: where u_src holds them, in picture coordinates
static const char fx_over[] = {
    FX_HEAD
    "uniform sampler2D u_warp;\n"
    "uniform vec2 u_origin;\n"
    "uniform vec4 u_box;\n"
    "void main() {\n"
    "    ivec2 p = ivec2(gl_FragCoord.xy - u_origin);\n"
    "    vec2 xy = texelFetch(u_warp, p, 0).xy;\n"
    "    if (any(lessThan(xy, u_box.xy)) || any(greaterThan(xy, u_box.zw)))\n"
    "        discard;\n"
    "    o_color = texture(u_src, vec2(xy.x, 1.0 - xy.y));\n"
    "}\n"};

// the order of Psyz_Shader, from 1
static const struct {
    const char* name;
    const char* vert;
    const char* frag;
    GLenum filter; // of the source texture
    // an RGBA16F pass before frag, which then reads its picture: of the size
    // of the source when warp is set, else of out_w x src_h
    const char* pre;
    const char* warp; // an RG32F picture of the output size, after geom_vert
    // used when the passes cannot run
    const char* plain_vert;
    const char* plain_frag;
} screen_shaders[] = {
    {"scanlines", fx_vert, fx_scanlines, GL_NEAREST},
    {"lcd", fx_vert, fx_lcd, GL_NEAREST},
    {"zfast", fx_vert, fx_zfast, GL_LINEAR},
    {"easymode", fx_vert, fx_easymode, GL_NEAREST, fx_easymode_h, NULL,
     fx_vert, fx_easymode_plain},
    {"geom", fx_vert, fx_geom, GL_NEAREST, fx_geom_lin, fx_geom_warp,
     fx_geom_vert, fx_geom_plain},
};

#endif
