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
static const char fx_easymode[] = {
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
// out); the aspect follows the picture on screen, not a fixed 4:3.
#define FX_GEOM_COMMON                                                         \
    "#define d 1.6\n"                                                          \
    "#define R 2.0\n"                                                          \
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
    "    stretch = maxscale();\n"
    "}\n"};

static const char fx_geom[] = {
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

// Hyllian's xBR-lv2 Shader
//
// Copyright (C) 2011-2016 Hyllian - sergiogdb@gmail.com
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
//
// Incorporates some of the ideas from SABR shader. Thanks to Joshua Street.
//
// libretro glsl-shaders, xbr-lv2.glsl.
// Changed: ported to this head; CORNER_C and the parameter defaults only
// (no "small details" path), the vertex stage work is in the fragment shader.
static const char fx_xbr[] = {
    FX_HEAD
    "#define XBR_SCALE 3.0\n"
    "#define XBR_EQ_THRESHOLD 15.0\n"
    "#define lv2_cf 2.0\n"
    "const vec3 rgbw = vec3(14.352, 28.176, 5.472);\n"
    "const vec4 delta = vec4(1.0 / XBR_SCALE);\n"
    "const vec4 delta_l = vec4(0.5 / XBR_SCALE, 1.0 / XBR_SCALE,\n"
    "                          0.5 / XBR_SCALE, 1.0 / XBR_SCALE);\n"
    "const vec4 delta_u = vec4(1.0 / XBR_SCALE, 0.5 / XBR_SCALE,\n"
    "                          1.0 / XBR_SCALE, 0.5 / XBR_SCALE);\n"
    "const vec4 Ao = vec4(1.0, -1.0, -1.0, 1.0);\n"
    "const vec4 Bo = vec4(1.0, 1.0, -1.0, -1.0);\n"
    "const vec4 Co = vec4(1.5, 0.5, -0.5, 0.5);\n"
    "const vec4 Ax = vec4(1.0, -1.0, -1.0, 1.0);\n"
    "const vec4 Bx = vec4(0.5, 2.0, -0.5, -2.0);\n"
    "const vec4 Cx = vec4(1.0, 1.0, -0.5, 0.0);\n"
    "const vec4 Ay = vec4(1.0, -1.0, -1.0, 1.0);\n"
    "const vec4 By = vec4(2.0, 0.5, -2.0, -0.5);\n"
    "const vec4 Cy = vec4(2.0, 0.0, -1.0, 0.5);\n"
    "const vec4 Ci = vec4(0.25, 0.25, 0.25, 0.25);\n"
    "vec4 df(vec4 A, vec4 B) {\n"
    "    return vec4(abs(A - B));\n"
    "}\n"
    "vec4 diff(vec4 A, vec4 B) {\n"
    "    return vec4(notEqual(A, B));\n"
    "}\n"
    "vec4 eq(vec4 A, vec4 B) {\n"
    "    return (step(df(A, B), vec4(XBR_EQ_THRESHOLD)));\n"
    "}\n"
    "vec4 neq(vec4 A, vec4 B) {\n"
    "    return (vec4(1.0, 1.0, 1.0, 1.0) - eq(A, B));\n"
    "}\n"
    "vec4 wd(vec4 a, vec4 b, vec4 c, vec4 d, vec4 e, vec4 f, vec4 g, vec4 h) {\n"
    "    return (df(a, b) + df(a, c) + df(d, e) + df(d, f) + 4.0 * df(g, h));\n"
    "}\n"
    "float c_df(vec3 c1, vec3 c2) {\n"
    "    vec3 t = abs(c1 - c2);\n"
    "    return t.r + t.g + t.b;\n"
    "}\n"
    "void main() {\n"
    "    vec4 edri, edr, edr_l, edr_u, px;\n"
    "    vec4 irlv0, irlv1, irlv2l, irlv2u;\n"
    "    vec4 fx, fx_l, fx_u;\n" // inequations of straight lines
    "    float dx = 1.0 / u_src_size.x;\n"
    "    float dy = 1.0 / u_src_size.y;\n"
    "    vec4 t1 = uv.xxxy + vec4(-dx, 0.0, dx, -2.0 * dy);\n" // A1 B1 C1
    "    vec4 t2 = uv.xxxy + vec4(-dx, 0.0, dx, -dy);\n"       //  A  B  C
    "    vec4 t3 = uv.xxxy + vec4(-dx, 0.0, dx, 0.0);\n"       //  D  E  F
    "    vec4 t4 = uv.xxxy + vec4(-dx, 0.0, dx, dy);\n"        //  G  H  I
    "    vec4 t5 = uv.xxxy + vec4(-dx, 0.0, dx, 2.0 * dy);\n"  // G5 H5 I5
    "    vec4 t6 = uv.xyyy + vec4(-2.0 * dx, -dy, 0.0, dy);\n" // A0 D0 G0
    "    vec4 t7 = uv.xyyy + vec4(2.0 * dx, -dy, 0.0, dy);\n"  // C4 F4 I4
    "    vec2 fp = fract(uv * u_src_size);\n"
    "    vec3 A1 = texture(u_src, t1.xw).xyz;\n"
    "    vec3 B1 = texture(u_src, t1.yw).xyz;\n"
    "    vec3 C1 = texture(u_src, t1.zw).xyz;\n"
    "    vec3 A = texture(u_src, t2.xw).xyz;\n"
    "    vec3 B = texture(u_src, t2.yw).xyz;\n"
    "    vec3 C = texture(u_src, t2.zw).xyz;\n"
    "    vec3 D = texture(u_src, t3.xw).xyz;\n"
    "    vec3 E = texture(u_src, t3.yw).xyz;\n"
    "    vec3 F = texture(u_src, t3.zw).xyz;\n"
    "    vec3 G = texture(u_src, t4.xw).xyz;\n"
    "    vec3 H = texture(u_src, t4.yw).xyz;\n"
    "    vec3 I = texture(u_src, t4.zw).xyz;\n"
    "    vec3 G5 = texture(u_src, t5.xw).xyz;\n"
    "    vec3 H5 = texture(u_src, t5.yw).xyz;\n"
    "    vec3 I5 = texture(u_src, t5.zw).xyz;\n"
    "    vec3 A0 = texture(u_src, t6.xy).xyz;\n"
    "    vec3 D0 = texture(u_src, t6.xz).xyz;\n"
    "    vec3 G0 = texture(u_src, t6.xw).xyz;\n"
    "    vec3 C4 = texture(u_src, t7.xy).xyz;\n"
    "    vec3 F4 = texture(u_src, t7.xz).xyz;\n"
    "    vec3 I4 = texture(u_src, t7.xw).xyz;\n"
    "    vec4 b = vec4(dot(B, rgbw), dot(D, rgbw), dot(H, rgbw), dot(F, rgbw));\n"
    "    vec4 c = vec4(dot(C, rgbw), dot(A, rgbw), dot(G, rgbw), dot(I, rgbw));\n"
    "    vec4 d = b.yzwx;\n"
    "    vec4 e = vec4(dot(E, rgbw));\n"
    "    vec4 f = b.wxyz;\n"
    "    vec4 g = c.zwxy;\n"
    "    vec4 h = b.zwxy;\n"
    "    vec4 i = c.wxyz;\n"
    "    vec4 i4 = vec4(dot(I4, rgbw), dot(C1, rgbw), dot(A0, rgbw),\n"
    "                   dot(G5, rgbw));\n"
    "    vec4 i5 = vec4(dot(I5, rgbw), dot(C4, rgbw), dot(A1, rgbw),\n"
    "                   dot(G0, rgbw));\n"
    "    vec4 h5 = vec4(dot(H5, rgbw), dot(F4, rgbw), dot(B1, rgbw),\n"
    "                   dot(D0, rgbw));\n"
    "    vec4 f4 = h5.yzwx;\n"
    // the lines below which interpolation occurs
    "    fx = (Ao * fp.y + Bo * fp.x);\n"
    "    fx_l = (Ax * fp.y + Bx * fp.x);\n"
    "    fx_u = (Ay * fp.y + By * fp.x);\n"
    "    irlv0 = diff(e, f) * diff(e, h);\n"
    "    irlv1 = (irlv0 * (neq(f, b) * neq(f, c) + neq(h, d) * neq(h, g) +\n"
    "        eq(e, i) * (neq(f, f4) * neq(f, i4) + neq(h, h5) * neq(h, i5)) +\n"
    "        eq(e, g) + eq(e, c)));\n"
    "    irlv2l = diff(e, g) * diff(d, g);\n"
    "    irlv2u = diff(e, c) * diff(b, c);\n"
    "    vec4 fx45i = clamp((fx + delta - Co - Ci) / (2.0 * delta), 0.0, 1.0);\n"
    "    vec4 fx45 = clamp((fx + delta - Co) / (2.0 * delta), 0.0, 1.0);\n"
    "    vec4 fx30 = clamp((fx_l + delta_l - Cx) / (2.0 * delta_l), 0.0, 1.0);\n"
    "    vec4 fx60 = clamp((fx_u + delta_u - Cy) / (2.0 * delta_u), 0.0, 1.0);\n"
    "    vec4 wd1 = wd(e, c, g, i, h5, f4, h, f);\n"
    "    vec4 wd2 = wd(h, d, i5, f, i4, b, e, i);\n"
    "    edri = step(wd1, wd2) * irlv0;\n"
    "    edr = step(wd1 + vec4(0.1, 0.1, 0.1, 0.1), wd2) *\n"
    "          step(vec4(0.5, 0.5, 0.5, 0.5), irlv1);\n"
    "    edr_l = step(lv2_cf * df(f, g), df(h, c)) * irlv2l * edr;\n"
    "    edr_u = step(lv2_cf * df(h, c), df(f, g)) * irlv2u * edr;\n"
    "    fx45 = edr * fx45;\n"
    "    fx30 = edr_l * fx30;\n"
    "    fx60 = edr_u * fx60;\n"
    "    fx45i = edri * fx45i;\n"
    "    px = step(df(e, f), df(e, h));\n"
    "    vec4 maximos = max(max(fx30, fx60), max(fx45, fx45i));\n"
    "    vec3 res1 = E;\n"
    "    res1 = mix(res1, mix(H, F, px.x), maximos.x);\n"
    "    res1 = mix(res1, mix(B, D, px.z), maximos.z);\n"
    "    vec3 res2 = E;\n"
    "    res2 = mix(res2, mix(F, B, px.y), maximos.y);\n"
    "    res2 = mix(res2, mix(D, H, px.w), maximos.w);\n"
    "    vec3 res = mix(res1, res2, step(c_df(E, res1), c_df(E, res2)));\n"
    "    o_color = vec4(res, 1.0);\n"
    "}\n"};

// the order of Psyz_Shader, from 1
static const struct {
    const char* name;
    const char* vert;
    const char* frag;
    GLenum filter; // of the source texture
} screen_shaders[] = {
    {"scanlines", fx_vert, fx_scanlines, GL_NEAREST},
    {"lcd", fx_vert, fx_lcd, GL_NEAREST},
    {"zfast", fx_vert, fx_zfast, GL_LINEAR},
    {"easymode", fx_vert, fx_easymode, GL_NEAREST},
    {"geom", fx_geom_vert, fx_geom, GL_NEAREST},
    {"xbr", fx_vert, fx_xbr, GL_NEAREST},
};

#endif
