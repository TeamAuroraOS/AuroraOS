# The SDK's 3D on a PC

`harness.c` builds the SDK's real 3D code (`sdk/runtime/app_g3d.c`,
`app_g3d_model.c`, `app_g3d_gltf.c`, `app_g3d_world.c`, `app_cgltf.c` and the
OS's `src/os/P3d9.c`) for a PC, draws scenes with it, and checks the
results. `pica.c` stands in for `gpu_p3d()`: it decodes the PICA200 command
lists the SDK builds, runs the vertex shader's assembled words through an
interpreter, and rasterises the triangles, so the frames can be looked at.

```
python3 sdk/tests/g3d/run.py        # -v shows the compiler command
```

`run.py` first writes `anim_test.glb` (a skinned, animated test model) with
`make_models.py`, turns it and the 3D PlayTest's two models into `.g3d` files
with `sdk/g3dconv.py` (which needs Pillow for the textured one), then builds
and runs the harness.

It needs a gcc that builds **32-bit** programs, since the SDK keeps GPU
addresses in 32-bit words: `gcc -m32` (on Debian or Ubuntu, install
`gcc-multilib`), or set `CC` to a 32-bit compiler. The pictures go to
`sdk/build/g3d` (git-ignored) as 400 x 240 BMPs:

| File | |
|------|--|
| `scene_2d.bmp` | a scene like the `scene3d` example's: a gradient sky, a tiled floor, a textured cube, a lit sphere, a see-through block over the cube, a sprite |
| `stereo_left.bmp`, `stereo_right.bmp` | the same with the 3D slider at the top |
| `many.bmp` | 1,500 cubes, which makes the command list grow |
| `orientation.bmp` | a textured quad and a sprite, each with the image's top left marked red |
| `lit_x.bmp` | a sphere lit from +X by the GPU lighting shader |
| `cull_cube.bmp` | a cube drawn with back faces culled |
| `target.bmp` | a scene drawn into a render target, then shown as a sprite |
| `anim_glb.bmp`, `anim_g3d.bmp` | the skinned test model posed by an animator, loaded from `.glb` and from `.g3d` |
| `model_test_room.bmp`, `model_player.bmp`, `model_anim_test.bmp` | each model from its `.glb` and its `.g3d` |

## What it checks

* the matrix helpers (`mat4_inverse`, rotation directions);
* a texture whose size is not a power of two (100 x 100, stretched to 128);
* where the sphere's centre lands, against `g3d_project()`;
* draw and triangle counts from `g3d_stats()`, and `g3d_culled()`;
* stereo: two eyes drawn, `g3d_select_eye()` moving 2D drawing to the right
  eye's picture and back, a present of the bottom screen alone keeping both
  eyes, a top screen drawn without 3D turning stereo off, and
  `g3d_stereo(0)` keeping it off with the slider up;
* the command list growing past its first 128 KB;
* texture orientation: an image's top left at texture coordinate (0, 0), on
  a mesh and on a sprite;
* lighting: the side facing the light brighter than the side away from it,
  a red light leaving the far side black, the four `g3d_debug_view()`
  steps, and an unlit mesh drawn at its own colours;
* culling: a closed cube losing its back faces (and keeping its front ones),
  a mirrored transform culling the right faces, and objects outside the view
  not drawn at all;
* render targets: a scene drawn into a 128 x 128 target and read back the
  right way up through a sprite;
* animation: a skinned bar bending, a spinning and scaling node's matrix at
  a given time, clips found by name, the same pose from `.glb` and `.g3d`;
* collision: rays, the ground under a point, a body walking up a step,
  sliding along a wall, stopped by a high box, jumping onto it and landing,
  and not standing up under a low slab;
* `.g3d` against glTF: each model's parts, vertices and indices the same
  through both loaders.

`shader_check.py` is separate: it needs picasso (devkitPro's PICA200
assembler), assembles `src/os/model.v.pica` and `sdk/runtime/g3d_lit.v.pica`
and compares every instruction and uniform register with the words in
`sdk/runtime/app_g3d_shader.h`. The lit program there was assembled by
hand, so run it once on a PC with devkitPro:

```
py sdk/tests/g3d/shader_check.py
```

## What it does not check

The hardware. The decoder follows the register meanings the OS's own 3D
code uses (`docs/gpu.md`, `docs/stereo3d.md`), and the screen mapping undoes
the top screen's quarter turn as `p3d_persp_stereo_tilt()` and
`p3d_ortho_tilt()` lay it out. The same assumptions draw the OS's 3D Model
screen and the Home Menu's banners on a console, but a mistake shared by the
SDK and this decoder would pass here and show only on a 3DS. Three things in
particular are worth looking at on a console, and each is one constant in
`sdk/runtime/app_g3d.c` if it is wrong:

* **Culling** (`G3D_CULL_BACK`): if the `scene3d` cube shows its inside
  instead of its outside, the PICA200 counts the winding the other way.
* **Render targets** (`G3D_TARGET_FLIP_Y`): if the `scene3d` minimap is
  upside down, the GPU writes a target's rows the other way.
* **The C-stick** (`sdk/runtime/app_hid.c`): read over I2C on a New 3DS;
  `hid_cstick_present()` says whether it answered.

On a New 3DS (2026-12-06): `scene3d` and `walker3d` ran at 60 fps, with the
C-stick, collision, culling, the render target's orientation (both constants
are right as they are) and GPU lighting working; each step of the lighting
checked with scene3d's light test (X).

The decoder samples textures at their first level, nearest texel, and does
no anti-aliasing, so its frames are rougher than a console's.
