# The SDK's 3D on a PC

`harness.c` builds the SDK's real 3D code (`sdk/runtime/app_g3d.c`,
`app_g3d_gltf.c`, `app_cgltf.c` and the OS's `src/os/P3d9.c`) for a PC, draws
scenes with it, and checks the results. Its stand-in for `gpu_p3d()` decodes
the PICA200 command lists the SDK builds and rasterises them, so the frames
can be looked at.

```
python3 sdk/tests/g3d/run.py        # -v shows the compiler command
```

It needs a gcc that builds **32-bit** programs, since the SDK keeps GPU
addresses in 32-bit words: `gcc -m32` (on Debian or Ubuntu, install
`gcc-multilib`), or set `CC` to a 32-bit compiler. The pictures go to
`sdk/build/g3d` (git-ignored) as 400 x 240 BMPs:

| File | |
|------|--|
| `scene_2d.bmp` | the `scene3d` example's scene: a gradient sky, a tiled floor, a textured cube, a lit sphere, a see-through block over the cube, a sprite |
| `stereo_left.bmp`, `stereo_right.bmp` | the same with the 3D slider at the top |
| `many.bmp` | 1,500 cubes, which makes the command list grow |
| `orientation.bmp` | a textured quad and a sprite, each with the image's top left marked red |
| `model1.bmp`, `model2.bmp` | the 3D PlayTest's room and player through `g3d_model_load()` |

## What it checks

* the matrix helpers (`mat4_inverse`, rotation directions);
* a texture whose size is not a power of two (100 x 100, stretched to 128);
* where the sphere's centre lands, against `g3d_project()`;
* draw and triangle counts from `g3d_stats()`;
* stereo: two eyes drawn, `g3d_select_eye()` moving 2D drawing to the right
  eye's picture and back, a present of the bottom screen alone keeping both
  eyes, a top screen drawn without 3D turning stereo off, and
  `g3d_stereo(0)` keeping it off with the slider up;
* the command list growing past its first 128 KB;
* texture orientation: an image's top left at texture coordinate (0, 0), on
  a mesh and on a sprite;
* glTF loading: parts, triangles and bounds.

## What it does not check

The hardware. The decoder follows the register meanings the OS's own 3D
code uses (`docs/gpu.md`, `docs/stereo3d.md`), and the screen mapping undoes
the top screen's quarter turn as `p3d_persp_stereo_tilt()` and
`p3d_ortho_tilt()` lay it out. The same assumptions draw the OS's 3D Model
screen and the Home Menu's banners on a console, but a mistake shared by the
SDK and this decoder would pass here and show only on a 3DS. The decoder
samples textures at their first level, nearest texel, and does no
anti-aliasing, so its frames are rougher than a console's.
