# AuroraOS native apps in C

Apps for AuroraOS can be written in plain C as well as in
[Auric](../auric-lang/README.md). A C app uses one header,
[`include/aurora_app.h`](include/aurora_app.h), for the screens, 2D and 3D drawn by
the GPU (with stereoscopic 3D), input, sound and streamed music, files, system information and the
network (HTTP), and the whole C standard library besides:
`printf()` writes to an on-screen console, `malloc()` has a 16 MB heap,
`fopen()` reads and writes the SD card, `time()` reads the console's clock,
`<dirent.h>` lists folders, BSD sockets reach the network, and `<math.h>`,
`qsort()`, `strtod()` and the rest are there.

`aurcc.py` builds it into an app container like the ones Auric produces, with
the magic `AURC` in place of `AUR1`, so Aurora knows it is a C app: the Home
Menu shows "C SDK" under its name, and Aurora makes its data folder before
starting it. C apps go in `SD:/Aurora/Apps/C`, which the Home Menu lists along
with `SD:/Aurora/Apps`, and start from the Home Menu, Files or the Terminal like
any other app. HOME returns to the Home Menu.

To publish one on aShop, upload the `AURC` `.bin` at
account.aurora3ds.xyz/developer as for an Auric app. aShop and the store's
website show "C SDK" under its name, and the console installs it into
`SD:/Aurora/Apps/C`. Only consoles on Beta 6 v0.1.5 or later are offered it,
since older ones refuse `AURC` files.

Apps can also be written in Rust, on the same runtime: see
[Writing apps in Rust](#writing-apps-in-rust).

```c
#include <aurora_app.h>
#include <stdio.h>

int main(void) {
  printf("Hello from C on AuroraOS!\n");
  printf("Press A to quit.\n");
  hid_wait(KEY_A);
  return 0;
}
```

## Contents

* [Quick start](#quick-start)
* [Writing an app](#writing-an-app)
* [The API at a glance](#the-api-at-a-glance)
* [The camera](#the-camera)
* [3D](#3d)
* [2D drawn by the GPU](#2d-drawn-by-the-gpu)
* [Music](#music)
* [Aurora Menu plugins](#aurora-menu-plugins)
* [The C library](#the-c-library)
* [Memory](#memory)
* [Building](#building)
* [Examples](#examples)
* [Writing apps in Rust](#writing-apps-in-rust)
* [How it works](#how-it-works)
* [Limits](#limits)
* [Licences](#licences)

## Quick start

You need **devkitARM** (`arm-none-eabi-gcc` on `PATH`; get it from
<https://devkitpro.org/wiki/Getting_Started>) and **Python 3.8 or newer**. On
Windows use the `py` launcher or another Windows Python: devkitPro's MSYS
`python`, which is often first on `PATH`, cannot read `C:\...` paths.

```
py sdk/aurcc.py new MyGame        # a folder with main.c and MyGame.icon
py sdk/aurcc.py build MyGame -o MyGame.bin
```

Copy `MyGame.bin` to `SD:/Aurora/Apps/C/` (make the `C` folder the first
time), boot Aurora and pick **MyGame** on the Home Menu, or type `MyGame` in
the Terminal. The first build compiles the SDK runtime (about 30 files);
later builds only compile the app.

`py sdk/aurcc.py version` checks that the compiler is found.

## Writing an app

### The frame loop

Most apps are a loop around `app_loop()`:

```c
int main(void) {
  while (app_loop()) {           /* show the last frame, wait, read input */
    if (hid_keys_down() & KEY_START)
      break;                     /* leaving main() goes back to the Home Menu */
    gfx_clear(SCREEN_TOP, COLOR_BLACK);
    gfx_print(SCREEN_TOP, 10, 10, FONT_TITLE, COLOR_WHITE, "Score %d", score);
  }
  return 0;
}
```

Each pass of `app_loop()` shows what was drawn since the last one, waits for
the next frame (60 per second), reads the buttons, the touchscreen and the
circle pad, and checks HOME. Drawing goes to an off-screen copy of each
screen, so a frame never shows half drawn. `app_quit()` makes the next
`app_loop()` return false.

A loop of your own can call `hid_scan()` once per pass and `gfx_present()` to
show the screens; `hid_wait(keys)` shows the screens and waits for a button.

### Leaving

Returning from `main()`, calling `exit()` and pressing HOME all go back to the
Home Menu. Functions registered with `atexit()` run first in each case, and
open stdio files are flushed and closed, so `atexit()` is the place to save a
game:

```c
static void save(void) { fs_write_file(path, &state, sizeof(state)); }
...
atexit(save);
```

Pressing L + Down + Select opens the Aurora Menu in apps launched from the
Home Menu ([`docs/amenu.md`](../docs/amenu.md)). The resident ARM11 system
service owns the chord and draws the sidebar independently of the app's input
and rendering loops. Updated C runtimes hide pad input from the app while the
menu is open. Home (Return to Home), and opening an app from the menu's Dock,
is delivered to this runtime at SDK boundaries: at start the runtime tells
the core it handles it (`app_caps`), and the core then passes it on, after
which the app leaves through `exit()` as HOME does. An app built with an
older SDK gets a "press HOME" notice instead, so rebuild existing `.bin`
files with `sdk/aurcc.py`. Power Off, Brightness and plugins are handled by
the resident service itself.

Aurora Menu plugins may read and write the app's memory and press its
buttons while it runs. The runtime helps them: it cleans its data cache when
the menu opens, flushes its caches when the menu closes or a plugin signals
a write (`mod_flush_seq`), and ORs a plugin's buttons (`mod_keys`) into every
button read. This is allowed for every app: `app_modding_allowed()` always
returns true, and `AURORA_APP_MODDING(0)` and `--no-modding` are kept only so
older sources still build.

HOME is noticed in `app_loop()`, `hid_scan()`, `hid_wait()` and `sys_sleep()`;
a long computation that calls none of them does not respond to it until it
does.

Closing the lid turns the screens off (the resident ARM11 core does that for
every app) and, in apps built with SDK 1.3 or later, pauses the app where it
next reads the buttons or waits: the `hid_` reads (so every `app_loop()`),
`sys_sleep()` and the C library's `sleep`, `usleep` and `nanosleep`. App
time stops meanwhile: `sys_millis()`, `sys_micros()`, `clock()`, the frame
pacing and `app_fps()` leave out the time the lid was closed, so a game
resumes where it was and a `sys_sleep(1000)` still sleeps one second of open
time; `time()` and `gettimeofday()` follow the real clock. Buttons still
held as the lid opens do not count as new presses. Sound already playing
keeps playing; stop it in your own code if that matters. The same blocking
rule as HOME applies: a loop that never reads the buttons or waits keeps
running in the dark. Apps built with SDK 1.2 or older keep running behind
the dark screens until they are rebuilt. See
[`../docs/power.md`](../docs/power.md), "Closing the lid".

### Your app's files

`app_dir()` is the folder for an app's own data: `SD:/Aurora/Apps/C/<name>`,
where `<name>` is the app's file name without `.bin`. `Bricks.bin` gets
`/Aurora/Apps/C/Bricks`, wherever `Bricks.bin` is on the card, so its data
stays put if the app is started from Files somewhere else. Aurora makes the
folder each time it starts an `AURC` app, so an app can save there from the
start and read the files back next time. Sounds, pictures and save files go
there. Renaming the `.bin` gives the app a new, empty folder.

```c
char path[300];
snprintf(path, sizeof(path), "%s/save.txt", app_dir());
FILE *f = fopen(path, "w");
```

An app built with `--magic AUR1` or `AOS1` gets no folder made for it; call
`fs_mkdir(app_dir())` before saving. `app_path()` is the app file itself.

Paths may be written `/Aurora/x.txt`, `Aurora/x.txt`, `sdmc:/Aurora/x.txt` or
`0:/Aurora/x.txt`; `.` and `..` work. The card is FAT, so names are
case-insensitive.

### Files inside the app (romfs:/)

New in SDK 1.9. An app can carry its pictures, sounds, models, levels and
text inside its own `.bin`, so the one file is the whole app: copying it, or
installing it from aShop, brings everything with it. Put the files in a
folder called `romfs` in the app's folder and build as usual; `aurcc.py`
packs it in (or use `--romfs DIR`, and `--no-romfs` to leave it out). The app
reads them as `romfs:/` paths:

```
MyGame/
  main.c
  romfs/
    level1.g3d
    sounds/jump.wav
```

```c
G3dModel *level = g3d_model_load("romfs:/level1.g3d");
int jump = snd_load("romfs:/sounds/jump.wav");
FILE *f = fopen("romfs:/text/intro.txt", "r");
```

Every way of reading a file takes them: the `fs_` calls, the C library's
`fopen()`, `stat()` and `opendir()`, and the loaders (`gfx_image_load()`,
`snd_load()`, `g3d_model_load()` and `g3d_texture_load()`,
`video_open_files()`).
A `.gltf` finds its `.bin` and pictures beside it in `romfs:/` as it does on
the card. Names ignore the case of A-Z, as the card's do, and `.` and `..`
work. `romfs:/` cannot be written (`EROFS`): saves still go in `app_dir()`,
and the working folder stays on the card.

Nothing is loaded up front: the first `romfs:/` path reads the list of files
(16 bytes a file, plus the names), and each file's bytes come straight from
the card as they are read, through a FatFs handle on the app's own file, so a
big pack costs no memory until it is used.

`py sdk/romfs.py list Game.bin` shows what an app carries; `extract`, `set`
and `strip` copy the files out, replace them and take them out without a
rebuild. The format is at the top of [`romfs.py`](romfs.py): the files come
after the app's code, colour icon and banner, with a footer at the very end,
so `appbanner.py` can still add or take out a banner, and the OS, which reads
none of it, starts the app as before. An app built with an older SDK cannot
read `romfs:/`.

### The network

Apps reach the internet over the Wi-Fi network saved in Settings > Wi-Fi, by
HTTP or, from SDK 1.4, HTTPS: an `https://` address goes over TLS 1.2 (BearSSL
on the ARM9, [`../docs/tls.md`](../docs/tls.md)), with the server's
certificate checked against the roots the OS trusts, and redirects to either
kind are followed; your `Authorization` and `Cookie` headers are not sent on
once a redirect changes the host, the port or drops TLS. HTTPS needs an AuroraOS
from Beta 7 on (ARM11 core 121 or later); on
an older one an `https://` request fails and `net_error()` says so. A
certificate that does not check out (expired, for another name, from an
authority not trusted) fails the request, with the reason in `net_error()`.
Apps built with SDK 1.3 or older have no TLS: rebuild them.

```c
HttpResponse *r = net_connect() ? http_get("https://example.com/") : NULL;
if (r) {
  printf("%d, %u bytes\n%s\n", r->status, (unsigned)r->length, r->body);
  http_free(r);
} else {
  printf("%s\n", net_error());   /* "no network saved: pick one in ..." */
}
```

* `net_connect()` joins the saved network unless the console is on it already
  (aShop, the Terminal or another app may have joined it; a join stays up until
  the console is turned off or the network drops). The first join takes about
  25 seconds.
* `http_get()`, `http_post()` and `http_request()` (any method, extra header
  lines) return the response whatever its status, or NULL when none came, and
  follow redirects. The request, with its headers and body, must fit in 2 KB,
  the response in 1020 KB. `http_download()` saves a file of any size, asking
  for it in pieces of up to 512 KB (Range requests) sized to take about three
  seconds each, and reports progress after each.
* `net_resolve()`, `net_ping()` and `net_address()` look up names, ping a
  host and give the console's own address. `net_tcp_exchange()` is plain TCP,
  once: it sends up to 2 KB and reads until the server closes the connection.
* **Every call waits until it is done.** The ARM11 core that runs the Wi-Fi
  also presents frames, plays sounds and reads touch and the circle pad, so
  while a call runs the screens keep their last frame, no new sound starts
  (`snd_play()` does nothing then) and touch and the circle pad do not
  change. A request usually takes well under a second, at most 15 per wait;
  an `https://` one adds its handshake, a second or two.
* `net_on_wait(fn)` gives a function to call about ten times a second while a
  call waits: it can draw (a spinner, the seconds) and `gfx_present()`, which
  the CPU then copies to the screens. It must not make network calls itself.
* HOME pressed during a call leaves the app once the call is over.

The `net` example joins with a spinner on the bottom screen, fetches a page,
pings a host and downloads the page into its data folder.

### Sockets

From SDK 1.6 the usual BSD calls work too, for code that wants its own
protocol over TCP, or UDP, rather than HTTP: `socket()`, `connect()`,
`send()`, `recv()`, `sendto()`, `recvfrom()`, `close()`, `getaddrinfo()`,
`poll()`, `select()` and the rest of the subset in [The C library](#the-c-library),
from `<sys/socket.h>`, `<netinet/in.h>`, `<arpa/inet.h>`, `<netdb.h>` and
`<poll.h>`. A socket descriptor works with `read()`, `write()` and
`fdopen()` as well.

```c
struct addrinfo hints = {0}, *res;
hints.ai_socktype = SOCK_STREAM;
if (getaddrinfo("example.com", "80", &hints, &res) == 0) {
  int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (connect(fd, res->ai_addr, res->ai_addrlen) == 0) {
    send(fd, request, strlen(request), 0);
    while ((n = recv(fd, buf, sizeof(buf), 0)) > 0)
      ...
  }
  close(fd);
  freeaddrinfo(res);
}
```

What the console's network allows, all of it run by the OS's ARM11 core:

* **TCP** (ARM11 core 124 or later): one connection at a time, for the
  whole app. `connect()` on a second socket fails with `EBUSY` until the first
  is closed; `close()` sends the FIN and returns at once, and the next
  `connect()` or network call waits for the core to finish it (4.5 s at
  most, then it resets the connection).
  The core keeps 16 KB of what you send and 32 KB of what comes in; a
  connection with nothing acknowledged for 20 s ends with `ETIMEDOUT`.
* **UDP** (ARM11 core 126 or later): one bound port at a time, so one UDP
  socket at a time. It is bound at its first `sendto()`, `recv()` or
  `connect()` if `bind()` did not, to a port from 49152 on. A datagram sent
  carries at most 524 bytes (`EMSGSIZE` above that); one received at most
  1472, and one that came in pieces (an IP fragment) is dropped. The core
  keeps 4 KB of datagrams to send and 8 KB received; what comes in while
  those 8 KB are full is dropped. Broadcasts to 255.255.255.255 need
  `SO_BROADCAST`. A datagram to a host on your own network whose address the
  core has not seen waits up to a second for its ARP answer, then is
  dropped. On an older core `socket(AF_INET, SOCK_DGRAM, 0)` fails with
  `EPROTONOSUPPORT`.
* **While a socket holds the TCP connection**, the other network calls
  (`http_get()` and the rest, `net_ping()`, a stream) fail, with
  "a socket holds the network connection: close it first" in `net_error()`,
  rather than take the connection away. Names already looked up still
  resolve; new ones, and UDP, work beside it from core 126. `net_connected()`
  says yes.
* **The first socket call joins** the saved network if the console is not on
  it yet, as `net_connect()` does (about 25 seconds), so ported code works
  unchanged; calling `net_connect()` first lets you show a spinner.
* **Blocking calls wait in the runtime**, which notices HOME, a closed lid and
  an ARM11 fault meanwhile and calls a `net_on_wait()` function ten times a
  second; unlike the `http_` calls, the screens, sound and touch keep working,
  since the core is free. `SO_RCVTIMEO` and `SO_SNDTIMEO` bound a wait;
  `O_NONBLOCK` (`fcntl()`, `SOCK_NONBLOCK`, `ioctl(FIONBIO)`), `MSG_DONTWAIT`,
  `poll()` and `select()` work as usual, a non-blocking `connect()` returning
  `EINPROGRESS` with `SO_ERROR` after. A non-blocking `connect()` still waits
  for its first packet to go out, which an ARP lookup can stretch to 3 s.
* **Keep it alive**: the core drops a socket the app has not touched for 15 s.
  `app_loop()`, `hid_scan()`, `sys_sleep()`, every socket call and a closed lid
  count as touching it, so this only bites a loop that does none of them.
  HOME and `exit()` close sockets (a FIN, then a reset after 1 s).
* **Listening** (core 127 and later; `EOPNOTSUPP` on an older core):
  `listen()` waits on the bound port (49152 if none) and `accept()` returns a
  new socket once a client connects. It is one TCP connection like the rest:
  while a socket holds it, no other can connect or listen (`EBUSY`), the
  backlog is ignored, and the listener waits again at the next `accept()`
  once the connection is given up.
* **Not there**: IPv6 (`EAFNOSUPPORT`), raw sockets, `sendmsg()`/`recvmsg()`,
  `SIGPIPE` (`send()` gives `EPIPE`), reverse lookups (`getnameinfo()` gives
  numbers), TLS on a socket (use `https://` with the `http_` calls),
  `getsockname()`'s port for TCP (0). `shutdown(SHUT_WR)` stops `send()` but
  the FIN waits for `close()`, since the core ends a connection soon after its
  FIN. TCP options are accepted and do nothing but `SO_LINGER` with 0 s, which
  makes `close()` reset the connection; `TCP_NODELAY` is how it works anyway.

The `sockets` example fetches a page over TCP, asks an NTP server for the time
over UDP and lists its data folder with `scandir()`.

### When the app was not started from the Home Menu

The GPU, sound, touch and the circle pad are run by the OS's ARM11 core, which
only an app the Home Menu (or Files or the Terminal) started has behind it.
`app_from_home()` says which. An app booted directly by the launcher as
`AURORAOS.BIN` (build with `--magic AOS1`) still draws, reads buttons and uses
the card, but draws with the CPU, stays silent, has no network and ignores
HOME.

## The API at a glance

Everything is declared, with comments, in
[`include/aurora_app.h`](include/aurora_app.h). Colours are `0xRRGGBB`
(`RGB(r, g, b)`), image pixels `0xAARRGGBB`.

| Area | Functions |
|------|-----------|
| App | `app_loop`, `app_quit`, `app_fps`, `app_delta`, `app_steps`, `app_from_home`, `app_path`, `app_dir` |
| Screens | `SCREEN_TOP` (400 x 240), `SCREEN_BOTTOM` (320 x 240, touch); `gfx_width`, `gfx_present`, `gfx_framebuffer`, `gfx_mark` |
| Shapes | `gfx_clear`, `gfx_pixel`, `gfx_get_pixel`, `gfx_rect`, `gfx_rect_blend`, `gfx_rect_outline`, `gfx_round_rect`, `gfx_gradient`, `gfx_line`, `gfx_circle`, `gfx_circle_outline`, `gfx_triangle` |
| Text | `gfx_text` (8x8), `gfx_text_scaled`, `gfx_print` (any font), `gfx_text_width`, `gfx_line_height`, `gfx_fonts_loaded`; fonts `FONT_MONO`, `FONT_SMALL`, `FONT_REGULAR`, `FONT_BOLD`, `FONT_TITLE` |
| Images | `gfx_image_load` (PNG with alpha, JPEG, BMP), `gfx_image_load_memory`, `gfx_image_new`, `gfx_image_free`, `gfx_image`, `gfx_image_part` (sprite sheets), `gfx_image_scaled`, `gfx_image_error` |
| Console | `printf` and stdout/stderr, `con_init`, `con_clear`, `con_color`, `con_move`, `con_cols`, `con_rows`; ANSI `ESC[2J`, `ESC[K`, `ESC[row;colH` and colours |
| Input | `hid_scan`, `hid_keys_down`, `hid_keys_held`, `hid_keys_up`, `hid_wait`, `hid_touch_held`/`down`/`up`, `hid_touch_x`/`y`, `hid_touch_in`, `hid_cpad`, `hid_cstick`, `hid_cstick_present`; `KEY_A` ... `KEY_Y`, `KEY_ZL`, `KEY_ZR`, `KEY_TOUCH`, `KEY_CPAD_*`, `KEY_CSTICK_*` |
| Sound | `snd_load` (WAV), `snd_play`, `snd_play_volume`, `snd_music`, `snd_music_volume`, `snd_stop_music`, `snd_stop_sounds`, `snd_unload_all`, `snd_available` |
| Music (streamed) | `music_play`, `music_play_once`, `music_stop`, `music_pause`, `music_resume`, `music_paused`, `music_playing`, `music_volume`, `music_get_volume`, `music_fade`, `music_fade_out`, `music_position`, `music_length`, `music_seek`, `music_loop`, `music_update`, `music_error`, `music_available`, `music_instant`, `MusicStats`, `music_stats` ([Music](#music)) |
| Files | stdio, plus `fs_read_file`, `fs_write_file`, `fs_exists`, `fs_is_dir`, `fs_mkdir` (with parents), `fs_dir_open`/`read`/`close`, `fs_available` |
| System | `sys_millis`, `sys_micros`, `sys_sleep`, `sys_time`, `sys_battery`, `sys_battery_tenths`, `sys_battery_temperature`, `sys_battery_millivolts`, `sys_charging`, `sys_is_new3ds`, `sys_user_name`, `sys_language`, `sys_accent`, `sys_power_off`, `sys_reboot` |
| 3D | `g3d_begin`, `g3d_begin_target`, `g3d_draw`, `g3d_draw_tinted`, `g3d_draw_model`, `g3d_draw_animator`, `g3d_sprite`, `g3d_sprite_part`, `g3d_end`, `g3d_background`, `g3d_project`, `g3d_stats`, `g3d_culled`, `g3d_init`, `g3d_error`; `G3dCamera`; meshes `g3d_mesh_new`, `g3d_mesh_update`, `g3d_mesh_free`, `g3d_mesh_texture`, `g3d_mesh_blend`, `g3d_mesh_alpha`, `g3d_mesh_cull`, `g3d_mesh_lighting`, shapes `g3d_mesh_cube`, `g3d_mesh_box`, `g3d_mesh_plane`, `g3d_mesh_sphere`; light `g3d_light`, `g3d_light_color`, `g3d_shade`, `g3d_debug_view`; textures `g3d_texture_load`, `g3d_texture_from_image`, `g3d_target_new`, `g3d_texture_smooth`, `g3d_texture_repeat`, `g3d_texture_free`; models `g3d_model_load`, `g3d_model_load_memory`, `g3d_model_mesh`, `g3d_model_bounds`, `g3d_model_node_find`, `g3d_model_node_matrix`, `g3d_model_clip_find`, `g3d_model_free`; animation `g3d_animator_new`, `g3d_animator_play`, `g3d_animator_update`, `g3d_animator_node_matrix`; collision `g3d_world_new`, `g3d_world_add_mesh`/`model`/`box`, `g3d_world_ray`, `g3d_world_ground`, `g3d_world_push_sphere`, `G3dBody`, `g3d_body_move`; stereo `g3d_stereo`, `g3d_stereo_on`, `g3d_eye_count`, `g3d_select_eye` ([3D](#3d)) |
| 2D (GPU) | `g2d_begin`, `g2d_begin_target`, `g2d_end`, `g2d_background`, `g2d_texture_load`, `g2d_texture_from_image`, `g2d_layer`, `g2d_blend`, `G2dCamera`, `g2d_camera`, `g2d_to_screen`, `g2d_to_world`; images `G2dRect`, `g2d_image`, `g2d_image_part`, `g2d_image_scaled`, `G2dSprite`, `g2d_sprite`, `g2d_draw`; shapes `g2d_rect`, `g2d_rect_gradient`, `g2d_rect_outline`, `g2d_line`; text `g2d_print`, `g2d_text`; sheets `G2dSheet`, `g2d_sheet`, `g2d_sheet_frame`, `G2dAnim`, `g2d_anim_frame`, `g2d_anim_done`; tilemaps `g2d_tilemap_new`, `_free`, `_set`, `_get`, `_fill`, `_draw`; `g2d_stats` ([2D](#2d-drawn-by-the-gpu)) |
| Maths | `Vec3`, `vec3`, `vec3_add`, `vec3_sub`, `vec3_scale`, `vec3_dot`, `vec3_cross`, `vec3_length`, `vec3_normalize`, `vec3_lerp`; `Mat4`, `mat4_identity`, `mat4_mul`, `mat4_translate`, `mat4_scale`, `mat4_rotate_x`/`y`/`z`, `mat4_rotate`, `mat4_transform`, `mat4_inverse`, `mat4_apply`, `mat4_apply_dir`; `G3D_PI`, `G3D_DEG` |
| Camera | `cam_allowed`, `cam_start`, `cam_stop`, `cam_ready`, `cam_frame_seq`, `cam_frame_bgr`, `cam_draw`, `cam_save_bmp`, `cam_set_led`; `CAMERA_FRONT`, `CAMERA_BACK` ([The camera](#the-camera)) |
| Network | `net_available`, `net_connect`, `net_connected`, `net_error`, `net_address`, `net_resolve`, `net_ping`, `net_on_wait`, `net_tcp_exchange`; `http_get`, `http_post`, `http_request`, `http_header`, `http_free`, `http_download`, `http_url_encode`; and BSD sockets ([Sockets](#sockets)) |

Notes:

* The Figtree fonts are the OS's. Since Beta 8 the runtime first takes the
  fonts the OS already decoded into its asset arena (their addresses are in
  the shared block at `0x233A8000` once the OS has booted), so an app does
  not depend on the pack's layout; otherwise it reads `SD:/Aurora/assets.pak`
  the first time a font is used. Without either, text falls back to the 8x8
  font (`gfx_fonts_loaded()` says which).
* `hid_cpad()` gives -127..127 on each axis, 0 in a small dead zone;
  `KEY_CPAD_*` act as buttons when the pad is pushed about a third of the way.
* The New 3DS's C-stick, ZL and ZR come from a chip of their own on the I2C
  bus, read only once the app calls `hid_cstick()` or `hid_cstick_present()`
  (call one at the start). `hid_cstick()` gives -127..127 like the circle
  pad, and `KEY_ZL`, `KEY_ZR` and `KEY_CSTICK_*` join the other buttons. On
  other models, or if the chip stops answering, they stay 0.
* `app_delta()` is the time the last frame took, in seconds, for movement
  that does not depend on the frame rate (`x += speed * app_delta()`);
  `app_steps()` runs a simulation at a fixed rate instead.
* Sounds are WAV files, 8 or 16-bit PCM at any rate, mono or stereo (mixed
  down). They play on the core's voices: seven for effects, one for looped
  music. They share a 10 MB pool and stay loaded until `snd_unload_all()`.
* The console starts on the top screen at the first output; `con_init()`
  moves it. It draws into the screen like the `gfx_` functions, wraps at 50
  columns (40 on the bottom) and scrolls. Text shows at the next
  `app_loop()`, `hid_wait()` or `gfx_present()`. It is 8x8 ASCII: other
  characters show as a blank cell.

## The camera

New in SDK 1.7 (Beta 8). An app can stream the back
or front camera at 320 x 240 while **Settings > Camera** is on; it is off by
default. `cam_start()` with the setting off shows a "Camera Off" pop-up on the
bottom screen until the user dismisses it, then returns false.

```c
if (cam_start(CAMERA_BACK)) {
  while (app_loop() && !(hid_keys_down() & KEY_B))
    if (cam_ready())
      cam_draw(SCREEN_TOP, 40);
  cam_save_bmp("last.bmp");     /* in the app's data folder */
  cam_stop();
}
```

Frames are column-major BGR24, the screens' own layout, so `cam_draw()` is a
plain copy; `cam_frame_bgr()` gives the frame for your own processing, and
`cam_frame_seq()` tells a new frame from the last. The notification LED
shines white while the camera streams (`cam_set_led(false)` cannot turn it off
then), and leaving the app stops the camera. The driver runs on the ARM11
core (core 150); details in [`docs/camera.md`](../docs/camera.md).

## 3D

New in SDK 1.8. The top screen can show 3D drawn by the GPU, the PICA200,
through the same path the OS's own 3D uses (the 3D Model screen and the Home
Menu's 3D banners), with stereoscopic 3D when the 3D slider is up. It is all
in [`include/aurora_3d.h`](include/aurora_3d.h), which `aurora_app.h`
includes, so a 3D app builds like any other. An app that draws no 3D does not
link any of it.

```c
G3dMesh *cube = g3d_mesh_cube(1.0f, RGB(80, 200, 160));
G3dCamera cam = {.position = {0, 1.5f, 4}, .target = {0, 0, 0}};
float spin = 0;

while (app_loop()) {
  Mat4 m = mat4_rotate_y(spin += 0.02f);
  g3d_begin(&cam);
  g3d_draw(cube, &m);
  g3d_end();                                     /* the 3D frame */
  gfx_print(SCREEN_TOP, 8, 8, FONT_SMALL, COLOR_WHITE, "%d fps",
            app_fps());                          /* 2D on top of it */
}
```

**A frame** is drawn between `g3d_begin()`, which takes the camera (where it
is, the point it looks at, the field of view), and `g3d_end()`, which draws
it into the top screen's backbuffer for the next `app_loop()` to show. Text,
shapes and images drawn with the `gfx_` functions after `g3d_end()` go on top
of the 3D, and the bottom screen is free for 2D as always. Units are the
app's own (glTF models are in metres); +Y is up and the camera looks along
its own -Z, as in OpenGL and glTF.

**Meshes** are triangles: `g3d_mesh_new()` takes vertices (position, texture
coordinate, colour and normal) and 16-bit indices, and copies them into
memory the GPU reads. `g3d_mesh_cube()`, `g3d_mesh_box()`, `g3d_mesh_plane()`
and `g3d_mesh_sphere()` make the usual shapes. A mesh is drawn as often as
needed with a transform each time (`mat4_transform()` builds one from a
position, a rotation and a scale). `g3d_mesh_update()` rewrites vertices for
meshes that change. How a mesh mixes with what is behind it is
`g3d_mesh_blend()`: solid, cut out by the texture's alpha (leaves, fences),
see-through (drawn after the solid meshes, far to near) or added on top
(glows, fire). `g3d_draw_tinted()` colours or fades one draw.

**Lighting** is worked out by the GPU for every vertex, every frame, by the
SDK's lit vertex shader: one directional light, like the sun, and an ambient
colour for the side facing away from it. `g3d_light()` sets the direction
and how bright the shadowed side is (and resets the colours to white and
grey, so call `g3d_light_color()` after it), `g3d_light_color()` the two colours,
and both can change every frame (a day going by, a flash). A mesh with
normals is lit (the shapes and models have them); `g3d_mesh_lighting(m,
false)` draws a mesh in its own colours, as for a sky or a glowing sign.
`g3d_shade()` still works the same light out on the CPU, for baking it into
an app's own colours. `g3d_debug_view()` shows one step of the lighting as colour
(the normals as given, turned, made unit length, or the light's strength),
for finding out why a model is lit wrongly.

**Culling** saves the GPU work twice over. Triangles turned away from the
camera are skipped (`g3d_mesh_cull()`; on for the shapes and for glTF
materials that are not double-sided), and a mesh whose bounding sphere is
outside the camera's view is not sent to the GPU at all; `g3d_culled()`
says how many draws that skipped.

**Textures** come from PNG (with alpha), JPEG or BMP files
(`g3d_texture_load()`), from `.g3t` files `g3dconv.py` made, or from a
`GfxImage` the app drew itself (`g3d_texture_from_image()`). Sizes that are
powers of two from 8 to 1024 are used as they are; others are stretched to
the next one. Mipmaps are made at load, so a texture takes about 5.3 bytes a
texel of the heap. Texture coordinate (0, 0) is the image's top left.
`g3d_texture_smooth(t, false)` keeps pixel art sharp.

**Render targets**: `g3d_target_new()` makes a texture the GPU can draw into
(up to 256 x 256, or 512 x 128), and `g3d_begin_target()` starts a frame
drawn into it instead of the screen; after `g3d_end()` it is a texture like
any other, on a mesh (a mirror, a security camera's screen) or as a sprite
(a map). Several targets can be drawn one after another before the screen's frame.

**Models**: `g3d_model_load()` reads glTF 2.0 files as Blender exports them,
`.glb` or `.gltf` with its files beside it: the meshes with their node
transforms, base colours, vertex colours, emission, base colour textures
(PNG or JPEG), the alpha modes, the nodes themselves, skins and animation
clips. Each part is a mesh that can be restyled. Nodes are found by name
(`g3d_model_node_find()`, `g3d_model_node_matrix()`), so empties placed in
Blender ("Spawn", "Coin.003") put things in a level.

**`.g3d` files** are the same models made ready on a PC by
[`g3dconv.py`](g3dconv.py), which follows the console's glTF rules exactly
and stores the textures already in the GPU's layout, so a model loads without
JSON, PNG or JPEG decoding: many times faster, and with less memory along
the way. `g3d_model_load()` takes either, so an app can start with `.glb`
files and switch later:

```
py sdk/g3dconv.py level.glb          # level.g3d beside it
py sdk/g3dconv.py grass.png --sharp  # grass.g3t, for g3d_texture_load()
py sdk/g3dconv.py assets/            # everything in a folder
```

It needs Python 3.8 or newer, and Pillow (`py -m pip install pillow`) for
textures.

**Animation**: a `G3dAnimator` is one posed copy of a model, so many
characters can share a model. `g3d_animator_play()` starts a clip (found by
name with `g3d_model_clip_find()`: "walk" finds "Armature|Walk"), fading
from the last one; `g3d_animator_update(a, app_delta())` moves it on, and
`g3d_draw_animator()` draws it. Nodes move as their clips say, and skinned
meshes (up to four bones a vertex, 256 bones a skin) are worked out on the
CPU in fixed point. `g3d_animator_node_matrix()` says where a bone is now,
to put a sword in a hand.

**Collision**: a `G3dWorld` holds triangles from meshes, models and boxes,
with a grid so each test looks only at the triangles nearby.
`g3d_world_ray()` finds the first triangle on a line (line of sight, a
camera kept out of walls, shooting), `g3d_world_ground()` the floor under a
point, and `g3d_world_push_sphere()` moves a sphere out of the walls. A
`G3dBody` is a character: an upright capsule that `g3d_body_move()` walks
towards a velocity, steps up ledges, slides along walls, stops under
ceilings, and lets fall and land; setting `velocity.y` jumps.

```c
G3dWorld *world = g3d_world_new();
G3dBody hero = {.position = {0, 0, 0}};
g3d_world_add_model(world, level, NULL);

while (app_loop()) {
  int x, y;
  hid_cpad(&x, &y);
  if ((hid_keys_down() & KEY_A) && hero.on_ground)
    hero.velocity.y = 6;
  g3d_body_move(&hero, world, vec3(x / 40.0f, 0, -y / 40.0f), 10, app_delta());
  ...
}
```

**Sprites**: `g3d_sprite()` and `g3d_sprite_part()` draw a texture, or a part
of it, in top-screen pixels over the 3D, scaled and faded by the GPU. Since
SDK 1.10 they are [2D drawing](#2d-drawn-by-the-gpu), and every `g2d_` call
works inside a 3D frame the same way: text, shapes, sprite sheets, layers.
`g3d_project()` says where a point of the world lands on the screen, for a
sprite or a 2D label that follows something.

**Stereoscopic 3D** needs nothing from the app: with the slider up, on a
model with a 3D screen, `g3d_end()` draws the scene once for each eye and
`app_loop()` shows both. Things at the camera's focus distance (the target,
unless `G3dCamera.focus` says otherwise) sit on the screen's surface; nearer
ones come out of it. `g3d_stereo()` makes the effect deeper or shallower, or
turns it off for the app. 2D drawn on the top screen after `g3d_end()` goes to
the left eye's picture, so a HUD is drawn once for each eye:

```c
for (int e = 0; e < g3d_eye_count(); e++) {
  g3d_select_eye(e);
  gfx_print(SCREEN_TOP, 8, 8, FONT_SMALL, COLOR_WHITE, "Score %d", score);
}
g3d_select_eye(0);
```

A frame that draws on the top screen without `g3d_end()`, such as a 2D menu,
puts the screen back in 2D until the next 3D frame. On an Old 3DS the 3D
switches on but shows no depth yet, as with the OS's own 3D
([`../docs/stereo3d.md`](../docs/stereo3d.md)).

**Speed.** The GPU does the work per vertex and per pixel; the CPU builds a
command list for each frame (a few hundred bytes a draw) and works out a
matrix for each draw in software, since the ARM9 has no floating-point unit.
Fewer, larger meshes are faster than many small ones: a few hundred draws a
frame is reasonable, and 3D doubles the work. Skinning is CPU work too, roughly
a microsecond or two a vertex by estimate (not yet timed on a console): a
character of a few thousand vertices is fine, a crowd of them is not, and an
animator out of view need not be updated. `g3d_stats()` gives the draws,
triangles and GPU time of the last frame. A mesh has at most 65,535 vertices.
Meshes, textures and the command list (128 KB, growing to at most 1 MB) come
from the `malloc()` heap, as does the right eye's picture (288,000 bytes) once 3D is
on.

`g3d_` needs the GPU, so it works only in an app started from the Home Menu,
Files or the Terminal; elsewhere `g3d_init()` returns false and
`g3d_error()` says why. The [`scene3d`](examples/scene3d/main.c) example
shows the drawing side (light, culling, a render target, a model with its
first clip), and [`walker3d`](examples/walker3d/main.c) the game side: a
character walking, running and jumping around a level with collision, its
clips following what it does, and a third-person camera kept out of the
walls. [`examples/3D-PlayTest`](examples/3D-PlayTest/info.md) does the same
with the OS's 3D code directly (`P3d9.c`), as a test of it.

## 2D drawn by the GPU

New in SDK 1.10. The `gfx_` functions draw with the CPU, a pixel at a time;
the `g2d_` functions in [`include/aurora_2d.h`](include/aurora_2d.h) hand
2D to the GPU instead, on the top screen, the bottom screen or a texture:
sprites turned, scaled, tinted and faded, sprite sheets and animations,
tilemaps of any size, a camera that scrolls, zooms and turns, layers,
added light, and text in the OS's fonts. A screen full of sprites costs the
CPU little more than writing down where they go.

```c
G3dTexture *hero = g2d_texture_load("romfs:/hero.png");
G2dSheet sheet = g2d_sheet(hero, 16, 24);
G2dAnim run = {.first = 2, .count = 4, .fps = 10, .loop = true};
float t = 0;

while (app_loop()) {
  t += app_delta();
  g2d_begin(SCREEN_TOP);
  g2d_camera(&cam);                              /* the world */
  g2d_tilemap_draw(level, 0, 0);
  g2d_image_part(hero, g2d_sheet_frame(&sheet, g2d_anim_frame(&run, t)),
                 x, y);
  g2d_camera(NULL);                              /* the HUD */
  g2d_print(FONT_BOLD, 8, 8, COLOR_WHITE, "Score %d", score);
  g2d_end();

  g2d_begin(SCREEN_BOTTOM);                      /* the other screen */
  ...
  g2d_end();
}
```

**A frame** is drawn between `g2d_begin()` and `g2d_end()`, which draws it
into the screen's backbuffer for the next `app_loop()` to show, like
`g3d_end()`. It starts from the colour `g2d_background()` set (black at
first) and replaces what was on the screen; `gfx_` drawing after `g2d_end()`
goes on top. Both screens can have a frame each, one after the other.
`g2d_begin_target()` draws into a render target (`g3d_target_new()`), which
is then a texture for 2D or 3D. Inside a 3D frame, between `g3d_begin()` and
`g3d_end()`, the same calls draw over the 3D: a game's HUD, the same for
both eyes with the 3D slider up.

**Textures** are the 3D ones (`G3dTexture`). `g2d_texture_load()` keeps a
picture's pixels exactly: instead of stretching it to the power-of-two size
the GPU needs, as `g3d_texture_load()` does, it puts it at the top left of a
transparent canvas of that size, and draws it sharp. A part of it is a
`G2dRect` in the picture's own pixels. `g3dconv.py --2d` makes the same
texture as a `.g3t` file on a PC, so a big sprite sheet loads without PNG
decoding; `g2d_texture_load()` takes `.g3t` files too, and 3D textures and
render targets draw in 2D as well. At most 1024 x 1024 pixels.

```
py sdk/g3dconv.py hero_sheet.png --2d   # hero_sheet.g3t, pixels exact
```

**Drawing**: `g2d_image()`, `g2d_image_part()` and `g2d_image_scaled()` for
the plain cases, and `g2d_draw()` for a `G2dSprite` with every option: an
origin to place, turn and scale it about, flips, a colour multiplied in and
alpha (`g2d_sprite()` fills one in). `g2d_rect()`, `g2d_rect_gradient()`,
`g2d_rect_outline()` and `g2d_line()` draw shapes. `g2d_print()` and
`g2d_text()` draw text in any of the `gfx_print()` fonts: each font's letters
become a texture the first time it is used, smooth for the Figtree fonts and
sharp for `FONT_MONO`, which stays crisp magnified. `g2d_blend(G3D_ADD)`
adds what follows on top, for glows, fire and sparks.

**Order**: what is drawn later goes on top, unless `g2d_layer()` says
otherwise: a higher layer is always above a lower one, whatever order things
are drawn in. Each frame starts at layer 0 with alpha blending.

**Sprite sheets**: a `G2dSheet` cuts a texture into equal frames
(`g2d_sheet()`, with a margin and spacing if the sheet has them), numbered
across then down; `g2d_sheet_frame()` gives a frame's `G2dRect`. A
`G2dAnim` is a run of frames at a rate, once or looping, and
`g2d_anim_frame(&anim, seconds)` picks the frame to show, so an animation
needs only a timer.

**Tilemaps**: a `G2dTilemap` is a grid of tiles from a sheet (tile 0 is
none, otherwise the frame + 1, with `G2D_TILE_FLIP_X` and `_Y` to mirror
one). `g2d_tilemap_draw()` draws only the tiles in view, so a level can be
any size; `g2d_tilemap_get()` reads the grid back for a game's collision.

**The camera**: a `G2dCamera` shows a world bigger than the screen: the
world point it looks at, where on the screen that goes, a zoom and a turn.
Everything drawn after `g2d_camera(&cam)` goes through it, and after
`g2d_camera(NULL)` drawing is in screen pixels again, for a HUD.
`g2d_to_world()` turns a touch on the screen into a point of the world.

**Speed.** Everything drawn is a textured rectangle (a quad). A frame's
quads are sorted by layer and sent to the GPU in runs that share a texture
and a blend: a few thousand quads that use a handful of textures are a
handful of draws (`g2d_stats()` says how many of each). So keep a game's
sprites on few textures: sprite sheets, a tileset, an atlas. Quads off the
screen are dropped before they reach the GPU. The CPU still writes 160
bytes for each quad in software floating point, so tens of thousands a
frame is too many; a few thousand is fine.

`g2d_` needs the GPU, so an app started from the Home Menu, Files or the
Terminal. The [`sprites2d`](examples/sprites2d/main.c) example is a small
platformer on both screens: a scrolling, zooming tilemap level with
parallax hills, an animated hero, coins and sparks, a HUD, and a map of the
level on the bottom screen.

## Music

New in SDK 1.11. `snd_music()` plays a WAV loaded whole into the sound
pool, so a song is limited to what 10 MB holds as 16-bit PCM (under three
minutes in mono, and stereo is mixed down). The `music_` functions stream a
song instead: it stays in its file, in the app (`romfs:/`) or on the card,
and is decoded a little at every `app_loop()`, in stereo, into 512 KB of
memory however long it is.

```c
music_play("romfs:/level1.qoa");          /* loops */
...
music_fade(30, 0.5f);                     /* quieter under a dialogue */
music_fade_out(2.0f);                     /* then it stops */
music_play_once("romfs:/fanfare.qoa");
```

Songs are `.qoa` files ([QOA](https://qoaformat.org), "Quite OK Audio"): a
fifth of the size of 16-bit WAV, so a 3-minute stereo song is about 4.7 MB,
and simple enough to decode with integer arithmetic on the ARM9 as it plays
(about 3% of it for a stereo song). `qoaconv.py` makes them on a PC:

```
py sdk/qoaconv.py song.wav                    # song.qoa beside it
py sdk/qoaconv.py boss.mp3 -o romfs/boss.qoa  # MP3, OGG, FLAC... with ffmpeg
py sdk/qoaconv.py boss.ogg --loop-start 12.5  # an intro, then loops from 12.5 s
py sdk/qoaconv.py voice.wav --mono --rate 22050
```

It reads WAV itself and anything else through ffmpeg (on the `PATH`), and
brings songs over 32,728 Hz, the rate the console's sound hardware mixes at,
down to it. numpy makes it fast (seconds for a song, every frame at once);
without numpy it encodes as the reference encoder does, sample by sample,
which takes minutes. It prints the size and how close the result is to the
original.

**Looping**: `music_play()` loops, `music_play_once()` does not. A song can
have an intro: `qoaconv.py --loop-start` (and `--loop-end`) store the loop in
the file, and `music_loop(start, end)` changes it for the song that is
playing. Going round is seamless: the loop's start is written straight after
its end.

**Control**: `music_pause()` and `music_resume()`, `music_seek()` to a point
in seconds, `music_position()` and `music_length()`. `music_volume()` (0 to
100, 62 at first, like `snd_music()`, so effects carry over it),
`music_fade()` to a volume over some seconds, and `music_fade_out()`, which
stops at the end. Starting another song replaces the one playing, with a fade
of a few milliseconds. `music_error()` says why `music_play()` failed.

**Effects and the rest of the sound**: music plays on voices 6 and 7 of the
ARM11 core, a side each, so `snd_play()` effects and a `snd_music()` loop
play over it. `snd_stop_sounds()` and `snd_unload_all()` leave it playing.
A video uses the same two voices, so starting one stops the music.

**The core**: music needs core 125 or later, whose sound stream it uses (the
one video plays through), and is best from core 158, which says where the
sound hardware (CSND) is reading. On a console, working CSND's position
out from the core's clock made the music crackle and then die, though the
two clocks agree to 0.05%: CSND reads a little behind where the time says.
So from core 158 the runtime follows CSND's address instead (checking each
second that it moves as it should, and going back to the clock if not), and
only silences what was played well behind it. On an older core it goes by
the clock, and every song starts the stream afresh, so nothing that goes
wrong carries over to the next. From core 157 the core also sets the music's volume as it plays, so
fades and pauses are immediate, and keeps effects off its two voices; on an
older core the volume goes into the samples as they are decoded, so a change
is heard as far ahead as they have been decoded, up to two seconds.
`music_instant()` says which. `music_stats()` says how the music is keeping
time: CSND's address or the clock, how far apart they are, and how many
times CSND overtook what was decoded.

**Stalls**: about two seconds are decoded ahead, so a slow frame, or a load
of up to two seconds between `app_loop()` calls, is not heard. A longer one
goes quiet until the loop runs again, and past four seconds a moment of what
played before can come round again. A loading screen that takes longer can
call `music_update()` as it goes.

The [`music`](examples/music/main.c) example is a jukebox: two songs inside
it (one with an intro and a loop point), any `.qoa` files in its data folder,
every control above, and an effect to play over the music.

## Aurora Menu plugins

`aurcc` also builds plugins for the Aurora Menu: small relocatable binaries
(magic `AMNU`, at most 120 KB with their data) that go in
`SD:/Aurora/amenu/` and add a page to the menu's sidebar, draw a HUD over
both screens, or mod the running app. They use their own header,
[`include/aurora_amenu.h`](include/aurora_amenu.h), and get no C library:
everything goes through the `AmenuApi` table they are handed.

```
py sdk/aurcc.py new --amenu MyPlugin
py sdk/aurcc.py build --amenu MyPlugin -o MyPlugin.bin
```

The format, the callbacks, the API and how they run on both CPUs are in
[`docs/amenu.md`](../docs/amenu.md).

## The C library

The SDK links devkitARM's **newlib** and provides the system calls under it:

| | |
|--|--|
| `printf`, `puts`, `putchar`, stdout, stderr | the console |
| `fopen`, `fread`, `fwrite`, `fprintf`, `fscanf`, `fgets`, `fseek`, `remove`, `rename`, `stat`, `mkdir`, `rmdir`, `open`/`read`/`write`/`lseek`/`close` | the SD card (FatFs); 16 files open at once |
| `malloc`, `calloc`, `realloc`, `free` | a 16 MB heap |
| `time`, `gettimeofday`, `localtime`, `strftime` | the console clock as the Home Menu shows it (Settings > Clock included), counted on by the ARM9 timer |
| `clock`, `usleep`, `nanosleep`, `sleep` | the ARM9 timer, less any time the lid was closed |
| `rand`, `srand`, `qsort`, `bsearch`, `strtol`, `strtod`, `<string.h>`, `<ctype.h>`, `<math.h>` | as usual |
| `exit`, `atexit`, `abort`, `assert` | `exit` goes back to the Home Menu; `abort` and a failed `assert` show the message on the console and wait for HOME |
| `opendir`, `readdir`, `readdir_r`, `closedir`, `rewinddir`, `telldir`, `seekdir`, `scandir`, `alphasort` (SDK 1.6) | folders on the SD card, unsorted but for `scandir()`, without `.` and `..`; `d_type` is `DT_DIR` or `DT_REG` |
| `socket`, `connect`, `send`, `recv`, `sendto`, `recvfrom`, `bind`, `shutdown`, `close`, `getsockopt`, `setsockopt`, `getpeername`, `getsockname` (SDK 1.6) | IPv4 TCP and UDP through the ARM11 core, 8 sockets open at once; [Sockets](#sockets) says what the core allows |
| `getaddrinfo`, `freeaddrinfo`, `gai_strerror`, `gethostbyname`, `getnameinfo`, `inet_pton`, `inet_ntop`, `inet_aton`, `inet_addr`, `inet_ntoa`, `htons` and friends (SDK 1.6) | names through the network's DNS server; numbers only the other way |
| `poll`, `select`, `fcntl` (`O_NONBLOCK`), `ioctl` (`FIONBIO`, `FIONREAD`) (SDK 1.6) | sockets; files and the console count as always ready |

Not available: reading `stdin` (it is always at end of file), threads,
signals other than `abort`, listening sockets and IPv6. `rename()` replaces
an existing file, as POSIX says, and `localtime()` is the console's own time
(there are no time zones).

## Memory

| Range | Use |
|-------|-----|
| `0x22000000` up to `0x22F00000` | the app: code, data and `.bss` (15 MB); the build stops if it does not fit |
| `0x22F00000`-`0x23000000` | the stack, 1 MB, growing down from `0x23000000` |
| `0x23200000`, 1020 KB | the ARM11 core's network replies, copied out by `http_` calls |
| `0x233F0000`-`0x233FF140` | the core's TCP rings (sockets, HTTPS, streams), then its UDP rings |
| `0x23400000`, 10 MB | the sound pool (`snd_load`) |
| `0x23E00000` | the Wi-Fi firmware, staged there while `net_connect()` joins |
| `0x23E80000`, `0x23F00000` | the off-screen copies of the top and bottom screens |
| `0x23F40000` | the fonts, when used |
| `0x24000000`-`0x25000000` | the `malloc()` heap, 16 MB |
| `0x25100000`-`0x26900000` | scratch for loading images |

Big arrays belong in `malloc()` or `static` storage, not on the stack. The OS
keeps a copy of itself at `0x26000000` and the HOME return code at
`0x25004000`; an app that writes there through a wild pointer cannot go back
to the Home Menu (the console has to be restarted).

The ARM9 runs at 134 MHz with no floating-point unit and no divide
instruction: `float` and `/` work (in software) but cost more than on a PC, and
integer or fixed-point maths is faster in inner loops.

## Building

```
py sdk/aurcc.py build SOURCES... [-o APP.bin] [options]
```

`SOURCES` are `.c` (and `.s`) files, or folders: a folder brings every `.c`
inside it, at any depth (except folders named `build` and `romfs`), and its
first `*.icon` as the icon. Without `-o` the app is named after the first source or
folder.

| Option | |
|--------|--|
| `-o FILE` | the app file; its name is the app's name on the Home Menu |
| `--icon FILE` | the 32 x 32 Home Menu icon: a text `.icon` (32 lines of 32 characters, `#` lit, `;` comments, as in Auric) or a 32 x 32 `.png` (light, solid pixels lit) |
| `-I DIR`, `-D NAME[=VALUE]` | include folders and macros |
| `-O 0/1/2/3/s/g` | optimisation (default 2) |
| `--cflags "..."` | other compiler flags |
| `--magic AUR1` | an `AUR1` container instead of `AURC`, for an OS from before `AURC` (Beta v0.1.4 and earlier), which refuses `AURC` ("Not an AUR1 app") |
| `--magic AOS1` | an `AOS1` container, to boot as `AURORAOS.BIN` from the launcher |
| `--romfs DIR` | carry DIR's files inside the app, read as `romfs:/` ([Files inside the app](#files-inside-the-app-romfs)); without it an app folder's `romfs/` folder is used when there is one |
| `--no-romfs` | carry no files, even with a `romfs/` folder |
| `--banner FILE` | append a BNR Studio `.bnr` 3D banner (and its AIC1 colour icon) through `sdk/appbanner.py`; see [`docs/apps.md`](../docs/apps.md), "Colour icons and 3D banners" |
| `--video` | link the video engine ([Video](#video)) |
| `--amenu` | build an Aurora Menu plugin instead of an app ([Aurora Menu plugins](#aurora-menu-plugins)) |
| `--allow-modding`, `--no-modding` | accepted, but no effect: plugins may mod every app |
| `--build-dir DIR` | where objects go (default `sdk/build`, git-ignored) |
| `--rebuild` | compile the SDK runtime again |
| `-v` | show each compiler command |

Apps compile with the OS's ARM9 flags (`-mcpu=arm946e-s -march=armv5te
-marm -O2`), `-Wall -Wextra`, and link with `--gc-sections`, so only the
runtime code an app uses ends up in it: a `printf` hello world is about 87 KB,
the Bricks example 167 KB. The link map is left beside the objects
(`sdk/build/apps/NAME/NAME.map`).

`py sdk/aurcc.py new NAME [--dir DIR]` starts a project: `NAME/main.c` (a
small program to change) and `NAME/NAME.icon`. With `--amenu` it writes an
Aurora Menu plugin's `main.c` instead.

The tool's own tests: `py sdk/tests/test_aurcc.py` (the build test runs when
`arm-none-eabi-gcc` is on `PATH`). The runtime's own tests run its real code
on a PC against a model of the ARM11 core: `py sdk/tests/host/run.py`
([`tests/host/README.md`](tests/host/README.md)).

## Examples

| Folder | |
|--------|--|
| [`examples/hello`](examples/hello/main.c) | `printf` on the console: the app's path, the user's name, the console model |
| [`examples/demo`](examples/demo/main.c) | a tour: shapes, all fonts, a ball the circle pad pushes, the clock and battery, painting with the stylus, **X** saves the picture as a BMP with stdio; `sprite.png` and `bounce.wav` in its data folder are used when there |
| [`examples/bricks`](examples/bricks/main.c) | a breakout game: D-pad, circle pad or touch; the best score saved through `atexit()`; optional `paddle.wav`, `brick.wav`, `lost.wav` |
| [`examples/net`](examples/net/main.c) | the network: joins with a spinner from `net_on_wait()`, fetches a page (A), pings a host (Y), downloads the page into its data folder (X) |
| [`examples/system_menu`](examples/system_menu/main.c) | checks L + Down + Select while the app uses Down and Select for gameplay |
| [`examples/romfs_demo`](examples/romfs_demo/main.c) | files inside the app: a picture, a sound and text from its `romfs/` folder, read through `romfs:/` with `opendir()`, `fopen()`, `fs_read_file()`, `gfx_image_load()` and `snd_load()`; the bottom screen says which worked |
| [`examples/sockets`](examples/sockets/main.c) | BSD sockets and `<dirent.h>`: a page over a TCP socket (A), the time from an NTP server over UDP (X), the data folder through `scandir()` (Y) |
| [`examples/scene3d`](examples/scene3d/main.c) | 3D: a textured cube over a tiled floor, a sphere, a see-through block, a glowing sprite, lit by a light that circles them, labels that follow them, a map drawn into a render target, stereoscopic 3D; a `model.g3d` or `model.glb` in its data folder is shown too, playing its first clip ([3D](#3d)) |
| [`examples/sprites2d`](examples/sprites2d/main.c) | 2D drawn by the GPU: a small platformer with a tilemap level that scrolls and zooms, parallax hills, an animated hero from a sprite sheet, turning coins, sparks added as light and a HUD on the top screen, and a map of the level and the frames' numbers on the bottom screen, all `g2d_`; its pictures are inside it (`romfs/`, drawn by `make_art.py`; the tiles a `.g3t` from `g3dconv.py --2d`) ([2D](#2d-drawn-by-the-gpu)) |
| [`examples/music`](examples/music/main.c) | streamed music: a jukebox of two songs made by `make_music.py` (one with an intro and a loop point stored by `qoaconv.py --loop-start`) and any `.qoa` files in its data folder, with play, play once, pause, seek (L/R or a tap on the bar), volume, fade out, and a sound effect over the music ([Music](#music)) |
| [`examples/walker3d`](examples/walker3d/main.c) | a third-person character: walks, runs and jumps around a level with collision, its clips following what it does, with a camera the C-stick turns that stays out of walls; `level` and `player` (`.g3d` or `.glb`) from its data folder replace the built-in boxes |
| [`examples/3D-PlayTest`](examples/3D-PlayTest/info.md) | a third-person 3D test written on the OS's 3D code directly: a skinned player walks around a room model, with collision and a camera that avoids walls; built with its own `build.py` |
| [`examples/amenu_demo`](examples/amenu_demo/main.c) | an Aurora Menu plugin, not an app (`build --amenu`): a page that switches a status HUD on the top screen (see [`docs/amenu.md`](../docs/amenu.md)) |

```
py sdk/aurcc.py build sdk/examples/bricks -o Bricks.bin
```

## Writing apps in Rust

[aurora-rs](https://github.com/Belligerently/aurora-rs) is a Rust crate for
the API above. It links your Rust code with this SDK's runtime, the same one
`aurcc.py` uses, so the result is an ordinary `AURC` app for
`SD:/Aurora/Apps/C` and the Home Menu shows "C SDK" under its name, as for a
C app. It builds on stable Rust; apps are `#![no_std]` with `alloc`, and
`Vec`, `String` and `format!` use the same 16 MB heap.

It covers all of `aurora_app.h`: the screens and fonts, input, sound and
music, files and `romfs:/`, the system, the camera, the network (HTTP and
HTTPS, TCP and UDP sockets), 2D drawn by the GPU, and 3D with models,
animation and stereoscopic 3D. A panic shows its message and where it
happened.

```rust
#![no_std]

use aurora::*;

aurora::main!(main);

fn main() {
    while app_loop() {
        if keys_down().contains(Keys::START) {
            break;
        }
        Screen::Top.clear(Color::BLACK);
        Screen::Top.print(10, 10, Font::Title, Color::WHITE, "Hello from Rust!");
    }
}
```

You need devkitARM as for C, Python 3.9 or newer, Rust 1.89 or newer with
`rustup target add armv5te-unknown-linux-gnueabi`, and this checkout of
AuroraOS for the runtime. From a clone of aurora-rs:

```
python3 tools/aurora-rs.py new MyGame
python3 tools/aurora-rs.py build MyGame --aurora PATH-TO-AuroraOS
```

Its README covers the crate, its examples and how it is built.
[Speed Test](https://github.com/Belligerently/SpeedTest), a download,
upload and ping test, is an app written with it.

## How it works

An app is built from four parts: the app's objects; the SDK runtime in
[`runtime/`](runtime); the OS's own code it reuses (`src/screen.c` for
drawing, `src/os/Gpu9.c` for presents, `src/os/Touch9.c`, `src/os/Timer9.c`,
`src/i2c.c` and `src/power.c` for HOME, the clock and the battery, FatFs and
the SD driver, `src/image.c` and `src/jpeg.c`, `src/wavload.c`,
`src/assets.c` for the fonts, `src/os/crash.c` for the crash screen,
`src/os/AppNet.c` with `WiFiJoin.c` and `Crypto.c` for the network, and
`src/os/P3d9.c` and `Stereo9.c` for 3D); cgltf from `../lib/cgltf`; and
newlib. `aurcc.py` puts a generated header first (a branch over the
`AURICON1` icon block the Home Menu reads, see
[`../docs/apps.md`](../docs/apps.md)), links at `0x22000000` with
[`runtime/app.ld`](runtime/app.ld) and packs the result as `AURC`.

Before it starts an `AURC` app, the OS makes `SD:/Aurora/Apps/C/<name>`
(`aurora_c_data_make()` in `src/container.c`). The runtime's `app_dir()` uses
the same function to name the folder, so the two cannot disagree.

At start (`runtime/app_start.s`, then `app_entry()` in `runtime/app_main.c`):

1. The stack is set and `.bss` cleared.
2. The ARM9 exception vectors are pointed at the crash handler linked into the
   app; they still pointed into the OS the app replaced.
3. The timer and I2C start; the app's path is read from the launch block the
   OS writes at `0x25008100` (`AURORA_LAUNCH_INFO_ADDR` in
   `include/loader.h`). An app booted directly by the launcher, or built
   with `--magic AUR1` and run by an OS from before C apps (which lists only
   `SD:/Aurora/Apps`), has no block, so then the path is made from the name
   `aurcc.py` stored: `/Aurora/Apps/<name>.bin` if that file is there,
   otherwise `/Aurora/Apps/C/<name>.bin`.
4. Whatever buttons are held (the A that started the app) are not new presses.
5. With the ARM11 core there, `gpu_init()`; both screens are cleared to black
   and shown.
6. Constructors run, then `main()`; its return goes to `exit()`.

**Presents** copy each screen drawn on to the panel with the GPU, which
switches framebuffers at the vertical blank (both screens together when both
changed), so there is no tearing and `app_loop()` is paced by the display.
Without the GPU the CPU copies and the ARM9 timer paces the loop.

**HOME** is a flag the MCU raises; `hid_scan()` reads it over I2C once a frame
and calls `exit(0)`. `_exit()` closes files, stops the app's voices, puts the
newest frame back in framebuffer A and jumps to the OS's return stub, which
restores the Home Menu from its copy at `0x26000000`.

**A crash** (a data abort, a bad instruction) shows the OS's blue crash screen
with the registers. In an app it reads "HOME: back. Power off in 10s": HOME
returns to the Home Menu (`g_crash_poll` in `include/crash.h`), otherwise the
console powers off as it does after an OS crash. An ARM11 fault reported while
the app runs shows the same screen.

**The network** is `src/os/AppNet.c`, the OS's network client for apps,
shared with Auric. The app has replaced the OS, so it posts the core's Wi-Fi
commands itself (`AUDIO_CMD_WIFI_NET` for DNS, ping and one TCP exchange,
`AUDIO_CMD_WIFI_BOOT` to join) and waits for the core to acknowledge each. A
join reads `SD:/Aurora/wifi/network.txt`, stages the firmware at
`0x23E00000` and hands the core the network's name and WPA2 key
(`src/os/WiFiJoin.c`, which the OS uses too). HTTP is HTTP/1.0 with
`Connection: close`; the core reads the response into its 1020 KB buffer at
`0x23200000`, where it is parsed (chunked bodies undone, redirects followed)
and then copied into one `malloc()` block per response.
`runtime/app_net.c` keeps everything else off the core meanwhile: presents
go to framebuffer A by the CPU while a `net_on_wait()` handler runs, sounds
are dropped, and leaving waits for the call.

**System calls** for newlib are in `runtime/app_syscalls.c`: file descriptors
0-2 are the console, 3 to 18 are FatFs files (`runtime/app_fs.c`; a
`romfs:/` file is one of them, kept to its bytes of the app's file by
`runtime/app_romfs.c`), 19 to 26
sockets (`runtime/app_socket.c`), `_sbrk` hands out the heap, and the locks do
nothing (one thread). The socket code is reached through a table the first
`socket()` fills in, so an app that makes none does not link it.

**Sockets** move bytes through rings the ARM9 and the core share: a TCP socket
is a `WIFI_NETOP_TCP_BG` connection the core keeps going between its other work
(`appnet_tcp_open` in `src/os/AppNet.c`, `src/os/WiFiTcp.c`), and a UDP socket
the core's one UDP port (`appnet_udp_bind`, `src/os/WiFiUdp.c`); see
[`../docs/wifi.md`](../docs/wifi.md), *A connection in the background* and
*A UDP port for apps*. `app_poll_home()`, which the frame loop and every wait
call, tells the core the app is still using them. newlib's headers have no
sockets, so `include/` carries `<sys/socket.h>`, `<netinet/in.h>`,
`<netinet/tcp.h>`, `<arpa/inet.h>`, `<netdb.h>`, `<poll.h>` and
`<sys/ioctl.h>`.

**3D** (`runtime/app_g3d.c`) keeps a frame's draw calls until `g3d_end()`,
then builds a PICA200 command list from them with the OS's `P3d9.c`: the
render target, the vertex shader (the OS's `model.v.pica`, kept assembled in
`runtime/app_g3d_shader.h`), the backdrop, the solid meshes as drawn, the
see-through ones sorted far to near, then the 2D. `gpu_p3d()` has the
ARM11 core clear the GPU's render target, run the list and copy the frame into
the top screen's backbuffer, all before it returns. The shader code block
holds two programs, the OS's and the lit one (`runtime/g3d_lit.v.pica`); each
draw picks one with the entry point, and the light's direction and colours
are uniforms set once a frame. Before a draw is recorded its bounding sphere
is tested against the camera's six planes. A render target is a texture's
memory given to the GPU as the colour buffer, with the GPU's usual depth
buffer; the copy to the screen that `gpu_p3d()` always makes goes to a
scratch buffer instead (288,000 bytes of the heap, from the first target
drawn). With the 3D slider up
(`Stereo9.c` reads it and switches the screen and its parallax barrier), each
eye gets a list with its own projection, the right eye's frame going to a
buffer of its own, and `app_present()` shows both eyes and the bottom screen
at one blank (`GPU_OP_PRESENT_ST`) through a hook `app_g3d.c` sets, so 2D
apps link none of it. glTF files go through `runtime/app_g3d_gltf.c` and
cgltf (`runtime/app_cgltf.c`) into a common form that `.g3d` files are read
into as well (`runtime/app_g3d_model.c`), which then builds the model: parts
that never move are baked into place, and animated ones keep their node or
their skin, in fixed point, for the animator. Collision is
`runtime/app_g3d_world.c`. The 3D code was checked on a PC by
[`tests/g3d`](tests/g3d/README.md), which runs it and rasterises the command
lists it builds.

**2D** (`runtime/app_g2d.c`) turns each `g2d_` call into quads: four
corners already through the camera, a texture's coordinates, a top and a
bottom colour, a layer and a blend. Quads wholly off the frame are dropped.
At the frame's end they are sorted by layer (only when layers are mixed)
and written once into memory the GPU reads: an index pattern shared by every
quad, then the vertices, 40 bytes each (position, texture coordinate,
colour), cut into runs wherever the texture or the blend changes. The
command list `app_g3d.c` builds then draws each run with one indexed draw,
the texture multiplied by the vertex colour, through the OS's own vertex
shader. A 2D frame is a 3D frame with no meshes: the same `gpu_p3d()`
clears, draws and copies it into the top screen's backbuffer. The bottom
screen's framebuffer has the same layout, a column of 240 pixels at a time,
so a bottom frame is drawn as a top one into the scratch buffer and its
first 320 columns are copied across; no change to the ARM11 core was
needed. Text comes from the fonts the runtime already has: the Figtree
fonts' glyph atlas becomes a white texture whose alpha is the coverage, and
the 8x8 font is drawn into a 128 x 64 texture.

**Music** (`runtime/app_music.c`) uses the stereo stream core 0 runs for
video (`Video11.c`, `Audio11.c`'s `audio11_stream()`): two looping rings of
16-bit samples, one a side, on voices 6 and 7, started through `VideoMail`
(`include/video.h`) without a command. Its rings come from the heap, 256 KB
each (4 s at 32,728 Hz). Where CSND has got to comes from core 158's
`audio_pos`, the address its left channel is reading, with core 0's clock
only to count laps of the rings over a long stall; on older cores, or if the
address does not move as the clock does, from the clock and the rate CSND
should run at for that divider. At every `app_loop()` the runtime silences
what was played until 4,096 samples before CSND and decodes ahead, up to two
seconds:
QOA keeps its predictor's state at the top of each frame of 5,120 samples,
and every frame but the last is the same size, so a seek is one read and a
short decode, and a loop is a seek done as the decoder reaches the loop's
end. The decoder's inner loop does nothing but decode into a 1,024-sample
buffer; copying into the rings, an older core's volume and the fade-in after
a cut are separate. A cut (stop, pause, seek, another song) is made 2,048
samples (62 ms) ahead of what is playing, with a 256-sample fade. The ARM9
caches the mail, and core 0 writes into the same cache lines, so each field
is invalidated before it is read or changed and cleaned straight after.

**Folders** through `<dirent.h>` use devkitARM's header, whose `DIR` is
libsysbase's; libsysbase is not linked, so `runtime/app_dirent.c` fills that
`DIR` in over `fs_dir_open()`.

| File | |
|------|--|
| `include/aurora_app.h` | the public API |
| `runtime/app_start.s` | crt0, `_init`/`_fini`, the cache helpers `Gpu9.c` uses |
| `runtime/app.ld` | the link: header and `_start` first, `.bss`, the size check |
| `runtime/app_main.c` | start-up, `app_loop`, HOME, leaving, the crash-screen hook, posts to the ARM11 core, `USER.dat` |
| `runtime/app_gfx.c` | screens, presents, shapes, text and fonts, images |
| `runtime/app_console.c` | the console behind stdout and stderr |
| `runtime/app_hid.c` | buttons, touch (with the user's calibration), the circle pad, the New 3DS's C-stick, ZL and ZR |
| `runtime/app_sound.c` | WAV loading and the core's voices |
| `runtime/app_fs.c` | paths, the file descriptor table, `fs_` functions |
| `runtime/app_romfs.c` | `romfs:/`: the files inside the app, found from the footer at the end of its `.bin` |
| `runtime/app_sys.c` | time, the clock, battery, the user's settings, power |
| `runtime/app_net.c` | the network: `net_` and `http_` over `src/os/AppNet.c`, CPU presents while a call waits |
| `runtime/app_socket.c` | BSD sockets, `poll`, `select`, `fcntl`, `ioctl`, `getaddrinfo` and the address helpers |
| `runtime/app_dirent.c` | `<dirent.h>` |
| `include/aurora_3d.h` | the 3D API, included by `aurora_app.h` |
| `include/aurora_2d.h` | the GPU 2D API, included by `aurora_app.h` |
| `runtime/app_g2d.c` | GPU 2D: quads, sprites, shapes, text, sheets, tilemaps, the camera, sorting and runs |
| `runtime/app_music.c` | streamed music: the QOA decoder, the rings, loops, seeks, pauses, volume and fades |
| `runtime/app_g3d.c`, `runtime/app_g3d.h` | 3D: maths, light, meshes, shapes, textures, render targets, frames, culling, command lists, stereo |
| `runtime/app_g3d_model.c` | models: nodes, `.g3d` files, baking, skinning, animators |
| `runtime/app_g3d_gltf.c` | glTF files read into the common model form |
| `runtime/app_g3d_world.c` | collision: worlds, rays, the ground, bodies |
| `runtime/app_g3d_shader.h` | the two vertex shaders, assembled |
| `runtime/g3d_lit.v.pica` | the lit vertex shader's source |
| `runtime/app_cgltf.c` | cgltf's code and its number parser, for `<cgltf.h>` |
| `runtime/app_syscalls.c` | newlib's system calls, `assert`, `abort` |
| `aurcc.py` | the build tool |
| `g3dconv.py` | turns glTF models and pictures into `.g3d` and `.g3t` files |
| `qoaconv.py` | turns songs (WAV, or anything ffmpeg reads) into `.qoa` files for `music_play()` |
| `romfs.py` | the files an app carries for `romfs:/`: the format, and `list`, `extract`, `set`, `strip` |

## Video

`py sdk/aurcc.py build MyApp --video` adds the video engine, about 2 MB: H.264 and
AAC decoded on the ARM11's other cores, from fragmented MP4 with video and sound
in separate files. See `video_*` in `aurora_app.h`, [`docs/video.md`](../docs/video.md)
and `examples/videotest`. The first such build also compiles FFmpeg
([`lib/ffmpeg`](../lib/ffmpeg/README.md), LGPL), about two minutes. `json_*` and
`http_stream_*` are for every app.

## Limits

* One screen layer each, 24-bit colour. 3D is on the top screen only (GPU
  2D works on both), with
  one directional light (no point lights or shadows), no normal maps or
  per-pixel lighting, morph targets not played, and no stereoscopic depth on
  an Old 3DS yet ([3D](#3d)). The 3D was checked on a PC
  ([`tests/g3d`](tests/g3d/README.md)), and the `scene3d` and `walker3d`
  examples on a New 3DS (2026-12-06: lighting, culling, collision, the
  C-stick, 60 fps); not yet on an Old 3DS. GPU 2D (SDK 1.10) was checked
  on a PC the same way, and its `sprites2d` example on a console
  (2026-12-08). Streamed music (SDK 1.11) is checked on a PC against a
  model of the core and CSND (`tests/host`, `test_music.c`), and on a
  console with core 158 (2026-12-08: the `music` example, following CSND's
  address, no drift to speak of, no underruns). Its first run there, by the
  clock alone, crackled and died.
* The network is HTTP and HTTPS (TLS 1.2 only) over the saved Wi-Fi network,
  one call at a time, requests up to 2 KB and responses up to 960 KB
  (1020 KB before core 127; `http_download()` for bigger files), and BSD
  sockets: one TCP connection (which may be a listening one) and one UDP port
  at a time, UDP datagrams sent up to 524 bytes, no IPv6, no TLS on a socket or `net_tcp_exchange()`
  ([Sockets](#sockets)). The sockets are new: they were run on a PC against
  a model of the core, not yet on a console.
* One thread; no interrupts.
* `stdin` is empty; there is no on-screen keyboard API yet.
* `AURC` apps need this version of the OS; older ones refuse them (build
  with `--magic AUR1` for those).
* The SDK is new. It was checked on a PC (the runtime run against stubbed
  hardware, a RAM disk and real FatFs, with the frames looked at), and one C
  app, the CPU stress test in `../cpu-stress`, has run on a New 3DS; the
  examples have not been tried on a console yet.
  [`../docs/apps.md`](../docs/apps.md) says what was checked.

## Licences

The runtime and the OS code an app links are part of AuroraOS: GPL-3.0, with
`src/os/Gpu9.c` under GPL-2.0, and the network code (`src/os/AppNet.c`,
`WiFiJoin.c`, `Crypto.c`, `WiFiTcp.c`, part of the Wi-Fi driver) under
GPL-2.0 too, as is `WiFiUdp.c` (see the main [README](../README.md#license)). BearSSL
(`../lib/bearssl`, for HTTPS) and cgltf (`../lib/cgltf`, for glTF models) are
under the MIT licence.
newlib is under its own BSD-style licences. An app built with the SDK
contains that code, so its distribution follows those licences.
