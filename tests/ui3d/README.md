# The 3D slider's layers, on a PC

`run.py` builds `test_ui3d.c` with `src/os/Stereo2d.c` and `src/os/P3d9.c`
as they are, using the host's gcc, and runs it:

    py tests/ui3d/run.py          # Windows
    python3 tests/ui3d/run.py     # elsewhere (-v shows the compiler command)

It checks, against plain references written in the test:

* `s2d_shift()` for shifts of 0 to past the screen's width, both ways, and
  that the bulk copied separately (as the GPU does on the console) plus
  `s2d_shift_edges()` gives the same frame;
* `s2d_overlay()` on a made-up screen (a card, 500 scattered pixels, one drawn
  pixel that happens to be the wallpaper's colour): every content pixel at the
  screen in both eyes, every wallpaper pixel left where the shift put it, the
  rows above `top` untouched, and the count it returns;
* `s2d_bar()` apart and in place, both ways, for the two bar heights;
* the bar's check values: the same bar matches, a change below it does not
  count, any channel changed in it does;
* `s2d_converge()` for near and far scenes, flat ones and one-sided room: the
  farthest and nearest points land at the room's edges (or inside it when the
  eye offset is capped), split in the room's ratio, and with the real
  `p3d_persp_stereo_tilt()` both eyes' pictures of a point are as far apart as
  `s2d_disparity()` says, the screen depth has none, and behind it the right
  eye's picture is to the right.

With Pillow it writes `build/ui3d/anaglyph.png`, a screen put together the
console's way (red left eye, cyan right): the striped wallpaper behind, the
card on the screen, the bar in front. See [`docs/stereo3d.md`](../../docs/stereo3d.md),
"3D on the OS's own screens".
