/* The vertex shaders 3D apps draw with, assembled: two programs in one code
 * block, uploaded once and chosen per draw with p3d_entry().
 *
 * g3d_shader (instructions 0-6) is src/os/model.v.pica, the OS's own (the
 * 3D Model screen, the Home Menu's 3D banners and the 3D PlayTest use the
 * same program): clip position = mvp * position; the texture coordinate and
 * colour pass through. Its words are picasso's output, byte for byte what
 * the OS's Makefile writes to build/model_shbin.h.
 *
 * g3d_lit_shader (instructions 7-24) is sdk/runtime/g3d_lit.v.pica: the
 * same, with the colour multiplied by one directional light and an ambient
 * colour, worked out per vertex from the normal. It was assembled by hand,
 * following picasso's encoding (opcodes, operand descriptors and their
 * sharing, from picasso_assembler.cpp), by a script that reproduces the
 * first program's words exactly. To check it with picasso itself:
 *   py sdk/tests/g3d/shader_check.py
 * which assembles both files and compares every instruction.
 *
 * Vertex inputs, for both: v0 position (float4), v1 texture coordinate
 * (float2), v2 colour (float4), v3 normal (float3; the first program does
 * not read it). Outputs: position, texcoord0, colour. */
#ifndef APP_G3D_SHADER_H
#define APP_G3D_SHADER_H

#include "p3d.h"

static const u32 g3d_shader_code[25] = {
    /* model.v.pica */
    0x08020000u, 0x08021001u, 0x08022002u, 0x08023003u, /* dp4 outpos.xyzw */
    0x4C201004u, 0x4C402004u, 0x88000000u, /* mov outtc0, mov outclr; end */
    /* g3d_lit.v.pica */
    0x08020000u, 0x08021001u, 0x08022002u, 0x08023003u, /* dp4 outpos.xyzw */
    0x4C201004u, /* mov outtc0, v1 */
    0x06024180u, 0x06025181u, 0x06026182u, /* dp3 r0.xyz, nrm[i], v3 */
    0x06010803u, /* dp3 r0.w, r0, r0 */
    0x3E010005u, /* rsq r0.w, r0.w */
    0x22010806u, /* mul r0.xyz, r0, r0.w */
    0x06227800u, /* dp3 r1.x, light_dir, r0 */
    0x3222A880u, /* max r1.x, zero, r1 */
    0x22228887u, /* mul r1.xyz, light_col, r1.x */
    0x02229888u, /* add r1.xyz, ambient, r1 */
    0x20411108u, /* mul outclr.xyz, r1, v2 */
    0x4C402003u, /* mov outclr.w, v2 */
    0x88000000u, /* end */
};

static const u32 g3d_shader_opdesc[9] = {
    0x0006C368u, 0x0006C364u, 0x0006C362u, 0x0006C361u, 0x0000036Fu,
    0x00001FE1u, 0x003FC36Eu, 0x0000036Eu, 0x0006C36Eu,
};

static const u32 g3d_shader_consts[1] = {
    0,
};

/* Float uniforms (both programs share the first four). */
#define G3D_SHADER_UNIF_MVP       0u  /* 4 vectors */
#define G3D_SHADER_UNIF_NRM       4u  /* 3 vectors: the normal matrix's rows */
#define G3D_SHADER_UNIF_LIGHT_DIR 7u  /* towards the light, unit length */
#define G3D_SHADER_UNIF_LIGHT_COL 8u
#define G3D_SHADER_UNIF_AMBIENT   9u
#define G3D_SHADER_UNIF_ZERO      10u /* (0, 0, 0, 0) */

#define G3D_SHADER_MAIN     0u
#define G3D_SHADER_LIT_MAIN 7u

static const P3dShader g3d_shader = {
    g3d_shader_code, 25, g3d_shader_opdesc, 9, g3d_shader_consts, 0,
    G3D_SHADER_MAIN, 0x7u, 3u, 0x1u, 0x103u,
    {0x03020100u, 0x1F1F0D0Cu, 0x0B0A0908u, 0x1F1F1F1Fu, 0x1F1F1F1Fu,
     0x1F1F1F1Fu, 0x1F1F1F1Fu},
};

#endif
