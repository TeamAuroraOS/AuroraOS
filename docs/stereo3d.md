# Stereoscopic 3D and the PICA200's 3D pipeline

| Piece | File |
|-------|------|
| Top screen 2D/3D mode, parallax barrier, New 3DS mask | `src/os/Stereo11.c` (ARM11) |
| Stereo presents, mode-switch op | `src/os/Gpu11.c` (ARM11), `src/os/Gpu9.c` |
| Model, 3D slider, 3D LED | `src/os/Stereo9.c`, `include/stereo.h` |
| Barrier patterns and positions (QTM's) | `include/barrier.h` |
| Head tracking | `src/os/FaceTrack.c` (the face finder, PC test in `tests/facetrack/`), `src/os/Cam11.c` (`CAM_OP_TRACK`), `src/os/Stereo11.c` (`stereo11_track`), `ui3d_track()` in `src/os/Ui3d.c` |
| P3D command-list runner | `src/os/P3d11.c` (ARM11) |
| Command-list builder | `src/os/P3d9.c`, `include/p3d.h` |
| Vertex shader | `src/os/model.v.pica`, built by `tools/shbin2c.py` |
| The 3D Model screen | `src/os/Model3D.c`; see [`glb.md`](glb.md) |
| 3D in C apps (SDK 1.8) | `sdk/runtime/app_g3d.c` over `P3d9.c` and `Stereo9.c`; see [`sdk/README.md`](../sdk/README.md#3d) |
| 3D on the Home Menu and system screens | `src/os/Ui3d.c`, `include/ui3d.h`; the layers in `src/os/Stereo2d.c`, `include/stereo2d.h`; 3D banners in `src/os/Banner.c` |

**Status: working on a New 3DS** (P3D, the 3D screen and the barrier,
confirmed 2026-10-02 with the cube). Textured models drawn from vertex
buffers work as well; see [`glb.md`](glb.md). **Old 3DS: not working yet.** A
contributor tried it on an Old 3DS (PR 26, 2026-10-23): with the slider up
the top screen "turns on, but it doesn't actually show 3D, and just dims the
screen a bit". The dimming suggests the plain barrier did switch on; why
there is no depth (both eyes getting the same picture, or the PDC not in its
3D mode) has not been found. The 3DS XL and the 3D LED have no report.

## Nothing has to be dumped

Both halves are documented well enough to implement from published sources,
and other bare-metal software already does each of them:

* **The stereo display** (two framebuffers, the parallax barrier, the slider)
  is in GBATEK and 3dbrew, and libn3ds (profi200, derrek; the library under
  open_agb_firm) implements it from Nintendo's GSP module.
* **The New 3DS barrier** is a liquid-crystal mask driven by an I2C expander.
  TuxSH documented it in libctru's `qtm.h` and `qtmc.h`, down to the
  register writes.
* **The 3D pipeline (P3D)** is the PICA200's command lists, shaders and render
  targets. GBATEK has a register reference and a triangle sample, citro3d and
  libctru encode every register, and open_agb_firm runs P3D command lists on
  bare metal today.

Console data is only needed for refinements, all optional:

| Data | Where it lives | What it would add |
|------|----------------|-------------------|
| Slider calibration (`SVR2` min/max) | HWCAL in NAND (`ro/sys/HWCAL0.dat`), config block `0x00120000` | exact slider ends; Aurora uses bounds that cover every console's factory range instead |
| Backlight curves for 3D | HWCAL, block `0x00050002` | GSP makes the top screen brighter in 3D (half the pixels reach each eye); from core 119 Aurora does too, with libn3ds's default curve instead of the console's own ([`power.md`](power.md), "Screen brightness") |
| 2D/3D switching delays | HWCAL, block `0x00050006` | a few frames; Aurora waits two frames |
| New 3DS barrier centre | config block `0x00180001` (QTM calibration) | the console's own centre position; Aurora keeps its own instead (Settings > Display & Sound > 3D position) |

HWCAL sits in the console's encrypted NAND. libn3ds reads a copy dumped from
the console to `sdmc:/3ds/HWCAL.dat` (a NAND browser such as GodMode9 can make
one); Aurora could do the same later.

## How the stereo display works

### Two pictures, one screen

The top LCD is 800 pixels wide behind a parallax barrier: in 3D, every other
column of pixels is seen by one eye only. Its display controller (PDC0,
`0x10400400`) fetches either one 400-pixel picture and doubles each line (2D),
or a left and a right picture interleaved column by column (3D):

| Register | 2D (as Luma3DS leaves it) | 3D (GSP, via libn3ds) |
|----------|---------------------------|------------------------|
| `+0x24` lines per frame - 1 | 413 | 827 |
| `+0x2C`, `+0x30`, `+0x34` border, blank, sync start | 402 | 802 |
| `+0x40` interrupt lines | 402-406 | 802-806 |
| `+0x64` picture lines | 2-402 | 2-802 |
| `+0x70` format bits 4-6 | `0x40` (double each line) | `0x20` (left and right interleaved) |

The 2D mode doubles the clock as well as the lines, so both modes refresh at
the same 16.7 ms. `Stereo11.c` writes libn3ds's full 3D preset, after saving
what was there, and puts the saved values back for 2D. The panel is forced
black (`0x10202204`) for two frames around the change, as GSP does.

The right eye's address goes in `+0x94` / `+0x98`, next to the left eye's
`+0x68` / `+0x6C`. Aurora's three-framebuffer presents gained three right-eye
twins in VRAM (`GPU_FB_TOP_RA..RC`). A 2D frame points both eyes at the same
framebuffer, so the screen can stay in 3D mode and still show 2D pictures
correctly.

### The barrier

| Model | What switches the barrier on |
|-------|------------------------------|
| 3DS, 3DS XL | `0x10202004 = 0x0A390A39` (2.5 ms on/off PWM), then `0x10202000 = 0x00010001` |
| New 3DS, New 3DS XL | the same registers, and the mask expander below |
| 2DS, New 2DS XL | no barrier: 3D is never switched on |

The values come from libn3ds `LCD_setParallaxBarrier()`, written from GSP.
GBATEK lists the bits but was unsure of the value. Rosalina (Luma3DS) checks
bit 0 of `0x10202000` to know the top screen is in 3D on every model, which is
why Aurora writes it on the New 3DS too.

The New 3DS replaces the plain barrier with a mask of twelve repeating units
it can move, for "super-stable 3D". Per libctru `qtmc.h`:

1. Set GPIO3 bit 11 (`0x10147020`/`0x10147022`) as an output, high. This
   releases the expander from reset.
2. On I2C bus `0x10161000`, device `0x40` (a TI TCA6416A), set all pins to
   outputs (registers `0x06`, `0x07` = 0), then write 0 (every unit clear) to
   the outputs (`0x02`, `0x03`).
3. Write the pattern: bits 0-11 are the units (1 = opaque, bit 11 leftmost)
   and bit 12 is the polarity. **Then keep alternating it with
   `pattern ^ 0x1FFF`, about 100 times a second, for as long as it is on.**
   Liquid crystal held at one polarity carries a DC voltage; Nintendo's QTM
   alternates it at all times.

The patterns and their order are QTM's own (`include/barrier.h`), read from
its table in a dump of a console's QTM module (2026-12-08), so Aurora's
position numbers are QTM's. Before that Aurora used libctru's list, which runs
the other way round from QTM's, and a "fixed" pattern, `111100000111`, one
unit off the one QTM really shows with super-stable 3D off, `111000001111`
(between positions 5 and 6). On the first console tried the sharpest
position straight on was 6 in QTM's numbering. Aurora now shows the position
Settings keeps (Display & Sound > 3D position, 6 to begin with), and on a New
3DS moves it with the viewer's head (below); X on the 3D Model screen steps
through tracking, the twelve positions and QTM's fixed pattern. The ARM11 owns the expander's bus
(the ARM9 never uses bus `0x10161000`). Its core loop, the vertical-blank waits
and the P3D wait all call `stereo11_tick()`. That function times itself on the
core's private watchdog, used as a free-running counter, and writes the next
phase every 10 ms at 268 MHz (3.3 ms at 804 MHz). Going back to 2D writes the
all-clear pattern and stops alternating. All-clear with the common electrode
low puts no voltage across any unit.

How the 13 bits split between the expander's two output registers is
inferred: low byte to `0x02`, high byte to `0x03`, the way the chip's register
pair works and QTM's description reads. If the New 3DS shows no 3D, this is
the first thing to question.

### The slider and the LED

The MCU reports the slider's raw ADC value in register `0x08` (0-255). HWCAL's
`SVR2_Min` and `SVR2_Max` map it to 0.0-1.0. Factory values are 0x07-0x1B and
0xF2-0xFD, so Aurora treats 0x20 and below as off and 0xF0 and above as full.
The bottom screen shows the raw value.

MCU register `0x7F` byte 9 is the model (0 3DS, 1 3DS XL, 2 New 3DS, 3 2DS,
4 New 3DS XL, 5 New 2DS XL). On the 3DS and 3DS XL, MCU register `0x2C`
switches the 3D LED (1 on, 0 off); the New models have none.

### Eyes

Both renderers use the same off-axis stereo. Each eye's camera moves sideways
by half the eye distance, and its picture shifts back so that a point at the
convergence distance falls on the same pixel for both. That distance is the
depth of the model's nearest visible vertex, found every frame, so the closest
part sits on the screen's surface and the rest goes behind it (see
[`glb.md`](glb.md)). The eye distance is 3.5% of it at the slider's top. The
left eye is the negative offset. `p3d_persp_stereo_tilt()` puts this into
citro3d's `Mtx_PerspStereoTilt` layout. The software renderer's `eye` and
`conv` fields (`soft3d.h`) do the same in fixed point.

## Head tracking (New 3DS)

The mask has twelve positions because the slits must sit where the viewer's
eyes are: a head that moves sideways by a sixth of the distance between
the eyes needs the next position. With the slider up on a New 3DS or New 3DS
XL (and Settings > Display & Sound > Head tracking on, the default), the OS
watches the viewer with the front camera, as super-stable 3D does:

1. `ui3d_track(1)` asks the core for `CAM_OP_TRACK`: the front camera, 320 x
   240, with its frames kept on the core instead of turned into pictures for
   the ARM9 (`src/os/Cam11.c`). No light comes on (Nintendo's tracking shows
   none either), and nothing leaves the core: each frame is looked at and
   dropped.
2. After each frame the camera port is paused, the frame halved to 160 x 120
   grey, and searched for a face (`src/os/FaceTrack.c`): a frontal-face LBP
   cascade over a pyramid of eleven or so sizes (each 1.1 times the last),
   every 45 x 45 window, then the hits grouped as OpenCV groups them. Near the
   last face it looks first, at sizes close to its own, about 5,000 windows;
   with no face in view it searches everything, about 30,000, only every
   third frame. The face's centre is kept to a sixteenth of a pixel, since a
   pixel is a quarter of a position.
3. The centre becomes a position the way QTM does it (constants read from its
   dump): `position = centre + x * 38.1`, `x` running -0.5..0.5 across the
   picture, 38.1 = 301 mm (the viewing distance QTM assumes) x 12 x tan(66.4
   deg / 2) (the camera's field of view) / 62 mm (the eyes' distance). So a
   head moving about 10 mm at 30 cm needs the next position, which fits the
   optics: shifting the mask a whole period (twelve positions) moves the
   viewing zones by two eye distances. Up to core 160 Aurora took `x` as
   -1..1 and moved the barrier twice as far as the head. It is
   smoothed (half way each frame), held unless it is 40/256 of a position past
   the halfway point to the next (so it does not flicker between two), and
   written as the mask's pattern from the next alternation on
   (`stereo11_track()`). A face lost for 1.5 s puts the centre position back.
4. Settings > Display & Sound > Tracking direction turns it round, in case the
   camera's picture is mirrored the other way from what the barrier needs:
   with it wrong, the 3D breaks up as soon as the head moves.

The face model is KU Leuven's improved frontal face cascade (Puttemans,
Ergun and Goedemé, VISAPP 2017) that OpenCV ships, BSD licence, turned into
`include/face_cascade.h` by `tools/lbpcascade2c.py`. QTM itself uses a
commercial face library and its own models; nothing of those is used. What
was read from QTM is its pattern table and the numbers above.

Not done: QTM lights an infrared LED beside the camera in the dark; how it
switches it is not in QTM (it goes through the camera module's `cam:q`
service), so tracking needs some light. The camera runs for as long as the
OS's screens are in 3D, which costs battery, as super-stable 3D does.

## 3D on the OS's own screens

Since 2026-12-08 the 3D slider works on the Home Menu, in Settings, Files,
aShop, the Terminal and the other screens the OS draws, not only in the 3D
Model viewer and apps. The screens are still drawn flat, as before; what
changes is how a finished picture reaches the top screen. Every present to
it passes `gpu_present_hook` (`Gpu9.c`), which `Ui3d.c` sets, and with the
slider up the picture is split into three layers:

| Layer | What | Depth at the slider's top (pixels per eye) |
|-------|------|------------------------------------------|
| Front | the status bar, the Home Menu's or aShop's taller one | 3 in front of the screen (`UI3D_FRONT_PX`) |
| Middle | everything a screen drew: cards, lists, text, an app's banner | at the screen |
| Back | the wallpaper | 7 behind the screen (`UI3D_BACK_PX`) |

The depths scale with the slider. How a flat picture `M` becomes two
(`Stereo2d.c`, which has no hardware in it):

1. The wallpaper picture the OS keeps (`ui_wallpaper_top()`) is copied into
   each eye's frame moved sideways, to the left for the left eye and to the
   right for the right, which puts it behind the screen. The GPU copies the
   columns (the framebuffer is column-major, so a sideways move is a plain
   copy at an offset); the CPU repeats the edge column into the gap.
2. Every pixel of `M` below the bar that is not the wallpaper at the same
   place is copied into both eyes at that place (`s2d_overlay()`). Groups of
   four pixels that match are skipped with six word loads; a group that does
   not is settled pixel by pixel, so no wallpaper pixel beside a card comes
   along at the card's depth.
3. If the bar's rows of `M` are still what the status bar drew last (a check
   value per column, kept by `ui3d_bar_drawn()`), they are copied into both
   eyes moved the other way, which brings the bar out of the screen. A
   screen that drew over the bar keeps it at the screen instead.

Both eyes then go out in one `GPU_OP_PRESENT_ST`, with the bottom screen if
the present carried it. A screen whose background is not the wallpaper (a
photo, the camera) simply comes out as all middle layer. Frames of an
animation (a slide between screens, a cross-fade) go out flat, since they are
mostly moving content, and the still picture is put together once it ends.

A **3D banner** is drawn twice instead, one picture per eye, by the GPU
(`banner_draw_stereo()`): its backdrop moved like the wallpaper, and its
model through `p3d_persp_stereo_tilt()` with eyes the console chooses every
frame. It measures how near (`Zn`) and far (`Zf`) the scene reaches, each
mesh as a sphere about its node, then `s2d_converge()` finds the eye offset
and the depth that lands on the screen so the nearest point stands at most
2 pixels in front (2/3 of the bar's room, `UI3D_BANNER_FRONT`) and the
farthest at most 5.25 behind (3/4 of the wallpaper's, `UI3D_BANNER_BACK`):
with `k = 200 * eye / (tan_half * aspect)` a point `D` away moves
`k * (1/screen - 1/D)` pixels per eye, so
`k = (back + front) / (1/Zn - 1/Zf)` and
`1/screen = 1/Zf + (1/Zn - 1/Zf) * back / (back + front)`. The eye offset
is held to a tenth of `Zn`, so the two eyes never see round the model; a
scene that hits that limit has less depth, split the same way. A flat scene
gets none. The status bar is drawn into the left eye only, and the present
moves it into both.

The slider is read every 50 ms from `ui_idle()` (`g_ui_idle_hook`). Moving it
up from 0 turns 3D on (`stereo_enable()`, with the fixed barrier pattern);
two readings of 0 in a row turn it off again; a change of depth shows the top
screen again at once. The screen stays flat while something else owns it:
the 3D Model viewer (which runs its own 3D), the camera, Render Test and GPU
Test (`ui3d_suspend()`), and while a Wi-Fi command keeps the core busy,
since a stereo request would wait behind it. Before an app starts the OS
leaves 3D (`ui3d_off()`); apps run their own.

The two frames are the 3D Model viewer's (`0x26D60000` and `0x26DB0000`,
288,000 bytes each), free whenever it is not running. GPU Test shows how
many pictures were split, how many came as two eyes, and how long the last
took, in microseconds.

Limits: the Aurora Menu plugins' HUDs on the top screen are drawn into the
left eye only (the core draws them; drawing them twice would run each
plugin's tick twice per frame). An anti-aliased edge of text over the
wallpaper keeps a trace of the wallpaper at the screen's depth. On an Old 3DS
3D shows no depth yet, here as everywhere (see the status above).

## How P3D runs on Aurora

The GPU's registers are ARM11-only, so the work splits:

1. **The ARM9 builds a command list** (`P3d9.c`) in a 16-byte-aligned buffer
   in FCRAM. Each entry is a parameter, a header (register, byte mask, count,
   consecutive or not), and the rest of the parameters, padded to 8 bytes.
   The list ends with a write of `0x12345678` to `FINALIZE` (register
   `0x010`), padded to 16 bytes.
2. **The ARM11 runs it** (`GPU_OP_P3D` in `P3d11.c`):
   - Once only: `CFG11_GPUPROT = 0` (`0x10140140`), so the GPU can read FCRAM.
     Then `IRQ_CMP = 0x12345678`, `IRQ_MASK = 0xFFFFFFF0` (low) and
     `0xFFFFFFFF` (high), and `AUTOSTOP = 1`. Last, `START_DRAW_FUNC0 = 1`;
     libn3ds notes the first list hangs the GPU without it.
   - Each frame:
     - clear colour and depth with both fill engines at once;
     - write the list's size and address to `CMDBUF_SIZE0` / `CMDBUF_ADDR0`
       and kick `CMDBUF_JUMP0`;
     - poll bit 31 of `0x10400034` (the finalize interrupt), bounded;
     - acknowledge;
     - display-transfer the tiled RGBA8 render target into a linear RGB8
       framebuffer.
   - Every wait is bounded. A failure is reported as `GPU_P3D_*` and the
     screen falls back to the software renderer.
3. **Presenting** reuses the normal path: the frame lands in the top
   backbuffer (and `0x26DB0000` for the right eye), then a present or
   `GPU_OP_PRESENT_ST` shows it at the vertical blank.

What a frame's list sets, in order, follows citro3d:

| Step | Main writes |
|------|-------------|
| Render target | `0x18100000` RGBA8 colour, `0x18180000` 24-bit depth + 8-bit stencil, 240x400 (the screen on its side), viewport, no scissor |
| Shader | code and operand descriptors uploaded, entry point, output map |
| Inputs | position (float4), texture coordinate (float2) and colour (float4) |
| Fragment stages | no lighting (it is baked into the vertex colours); stage 0 is the vertex colour, or texture 0 x vertex colour |
| Backdrop | depth test off, no texture; citro2d's screen-space projection; 64 triangles of the gradient sent in immediate mode (`FIXEDATTRIB_INDEX = 0xF`) |
| Model | depth test GREATER with the depth buffer cleared to 0; the eye's matrix; one vertex buffer, and per material and primitive the state and `DrawElements` described in [`glb.md`](glb.md) |
| End | flush the tile cache, invalidate, finalize |

The vertex shader (`model.v.pica`) is one 4x4 transform and copies of the
texture coordinate and colour. The Makefile runs picasso
(`$(DEVKITPRO)/tools/bin/picasso`), then `tools/shbin2c.py` turns the binary
into `build/model_shbin.h`: code, operand descriptors, output map, constants
and uniform registers. Picasso ships with devkitPro's 3DS tools.

C apps (SDK 1.8) upload the same program with a second one after it in the
same code block, `sdk/runtime/g3d_lit.v.pica`, which also reads a normal
(input 3) and multiplies the colour by one directional light and an ambient
colour, worked out per vertex each frame; a draw picks a program with the
shader entry point (`p3d_entry()`). They also use face culling
(`p3d_cull()`) and render targets other than the screen (`p3d_target_at()`).
See [`sdk/README.md`](../sdk/README.md#how-it-works).

## What has been checked

On the PC, with no PICA200 to run on:

* **The generated list, decoded** (one eye of the 3D Model screen):
  - it parses exactly to its end and is a multiple of 16 bytes;
  - its setup matches, value for value, a citro3d list that open_agb_firm runs
    on real consoles: framebuffer `0x0118F0F0`, viewport `0x45E000` /
    `0x38111112` / `0x469000` / `0x3747AE14`, depth map `0xBF0000`, colour
    operation `0xE40100`, blend `0x76760000`;
  - attribute formats `0xF7F` / `0x2FF80000` (float4, float2, float4) and
    output map `0x03020100` / `0x1F1F0D0C` / `0x0B0A0908`.
* **The shader binary** (the cube's, built the same way as the model's)
  matches GBATEK's hand-assembled example layout.
* **The GPU matrices against the software renderer:** every cube corner lands
  on the same pixel (0.0000 px apart), for 8 yaws x 5 pitches x 3 eye
  offsets. That uses the screen mapping citro2d's projection defines, which
  round-trips exactly.
* **The software stereo pair:** rendered and viewed as an anaglyph. Points
  beyond the convergence distance separate one way and nearer ones the
  other, as the projection intends.

On a New 3DS (the cube, before models): P3D lists run, the PDC 3D preset
works, and the barrier's fixed pattern gives depth, which also bears out the
expander's byte split. With models, on the same console: vertex buffers,
`DrawElements`, mipmapped textures and the alpha modes. On an Old 3DS
(2026-10-23, reported in PR 26): 3D switches on and the screen dims, but there
is no depth. Not checked: the 3DS XL, the Old 3DS's 3D LED.

3D on the OS's screens (2026-12-08) has been checked on the PC only:
`tests/ui3d` (163 checks) runs `Stereo2d.c` against plain references (the
sideways moves, the GPU's bulk copy plus the CPU's edges, the overlay with
the bar's rows left out, the bar moved in place both ways, the bar's check
values), and the banner depths against the real `p3d_persp_stereo_tilt()`:
both eyes' pictures of the nearest and farthest points are as far apart as
`s2d_converge()` intends, the depth it puts on the screen has no disparity,
and behind it the right eye's picture is to the right. It writes an anaglyph
of a made-up screen. The OS builds; nothing of it has run on a console yet.

## On the console

1. Open **Settings > 3D Model Test**. The bottom screen should name the model. If it says
   `Software cube: GPU ...`, the reason after "GPU" is where it stopped
   (clear, command list or copy).
2. Raise the slider. The raw value should rise from near 0, and `3D on`
   should appear just above the bottom. The Old 3DS's 3D LED lights.
3. Look for depth. The nearest part of the model sits at the screen surface
   and the rest goes into the screen. With the slider at the bottom the
   screen goes back to 2D.
4. On a New 3DS, if the picture doubles rather than standing out, try X to
   step through the barrier positions. Note which one works, or whether none
   does: that points at the expander's byte split.

For the Home Menu and the other screens:

5. On the Home Menu with no banner, raise the slider: the wallpaper should
   sink behind the screen, the app's card stay on it and the status bar
   stand out in front. Lower it to the bottom: flat again after a moment.
6. Rest on an app with a 3D banner: its scene should have depth of its own
   between the bar and the wallpaper, the nearest part a little out of the
   screen. Move the slider while it plays.
7. Open Settings, Files and aShop with the slider up: slides between screens
   go flat while they move, then the layers come back.
8. Open 3D Model Test with the slider up and leave it again; start an app:
   it should start in 2D (or in its own 3D).
9. GPU Test's last line says how long the last picture took to put together
   (`last ... us`); please report it, with a screen of the Home Menu.

Head tracking (New 3DS):

10. In Settings > Other Settings > 3D Model Test with the slider up, the
    bottom screen should say `Barrier: tracking, face at N (M ms)` with your
    face in front of the console, in some light. Move your head slowly left
    and right: N should change and the 3D stay sharp. If it breaks up as soon
    as you move, set Settings > Display & Sound > Tracking direction to the
    other way and try again; please report which one works.
11. If straight on is not the sharpest, change Settings > Display & Sound >
    3D position (it shows at once with the slider up).
12. Report the `M ms`: how long the core took over the last frame.

| Symptom | Likely cause |
|---------|--------------|
| Home Menu: the wallpaper does not go behind, everything at the screen | the screen's background is not the wallpaper picture byte for byte (a theme picture still loading, say); or `ui_wallpaper_top()` differs from what was drawn |
| The status bar stays at the screen | something drew over its rows after `status_bar_draw()`, or a stale copy was pasted |
| Banners or menus slower with the slider up | putting a picture together costs the ARM9 a few milliseconds (GPU Test shows it); banners draw twice |
| Top screen black after raising the slider | 3D timing not accepted; the 2D values are restored when the slider goes down or B is pressed |
| A double image that does not resolve at any viewing angle | barrier off: on a New 3DS the expander; on an Old 3DS the barrier registers |
| Old 3DS: the top screen dims a little but stays flat (seen 2026-10-23) | not found yet; the barrier seems to be on while the eyes do not differ, so the first things to check are the right-eye framebuffer addresses (`+0x94`/`+0x98`) and the PDC's 3D format bits on that model |
| Depth inverted (near looks far) | eyes swapped: the sign of the eye offset in `draw_eyes()` |
| Faint flicker on the barrier (New 3DS) | the alternation period; `EXP_PERIOD` in `Stereo11.c` |
| Both screens stop updating on opening 3D Model | the first command list wedged the GPU, so presents stop too; power off, and report the bottom screen's last line |

## Licence notes

`Stereo11.c`, `P3d11.c`, `Stereo9.c`, `P3d9.c` and `tools/shbin2c.py` are
Aurora's own code under GPL-3.0. They reimplement register facts from GBATEK
and 3dbrew; from libn3ds (GPL-3.0, the same licence); and from libctru,
citro3d and citro2d (zlib). No code was copied from any of them. The small
changes in `Gpu11.c` / `Gpu9.c` stay under those files' GPL-2.0.
