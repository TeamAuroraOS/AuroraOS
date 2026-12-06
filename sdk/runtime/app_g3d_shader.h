/* The vertex shader 3D apps draw with: src/os/model.v.pica, the OS's own
 * (the 3D Model screen, the Home Menu's 3D banners and the 3D PlayTest use
 * the same program). clip position = mvp * position; the texture coordinate
 * and colour pass through. Vertex inputs: v0 position (float4), v1 texture
 * coordinate (float2), v2 colour (float4).
 *
 * This is picasso's output for that file run through tools/shbin2c.py,
 * byte for byte what the OS's Makefile writes to build/model_shbin.h, kept
 * here so building an app does not need picasso. Remake it if
 * model.v.pica changes:
 *   picasso -o model.shbin src/os/model.v.pica
 *   py tools/shbin2c.py model.shbin g3d_shader
 * then rename the guard and the UNIF define as below. */
#ifndef APP_G3D_SHADER_H
#define APP_G3D_SHADER_H

#include "p3d.h"

static const u32 g3d_shader_code[7] = {
    0x08020000u, 0x08021001u, 0x08022002u, 0x08023003u,
    0x4C201004u, 0x4C402004u, 0x88000000u,
};

static const u32 g3d_shader_opdesc[5] = {
    0x0006C368u, 0x0006C364u, 0x0006C362u, 0x0006C361u,
    0x0000036Fu,
};

static const u32 g3d_shader_consts[1] = {
    0,
};

#define G3D_SHADER_UNIF_MVP 0u /* 4 vectors */

static const P3dShader g3d_shader = {
    g3d_shader_code, 7, g3d_shader_opdesc, 5, g3d_shader_consts, 0,
    0u, 0x7u, 3u, 0x1u, 0x103u,
    {0x03020100u, 0x1F1F0D0Cu, 0x0B0A0908u, 0x1F1F1F1Fu, 0x1F1F1F1Fu,
     0x1F1F1F1Fu, 0x1F1F1F1Fu},
};

#endif
