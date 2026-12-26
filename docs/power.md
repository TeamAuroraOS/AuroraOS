# Clock, battery and power (MCU)

The console's management MCU carries the real-time clock, the battery gauge and
the power switch. Aurora talks to it over I2C, device 3 (bus 1, address
`0x4A`), through `src/power.c` / `include/power.h`.

Call `I2C_init()` once before using anything here. `os_main()` does this during
startup, before the first status bar is drawn.

## Registers

| Register | Meaning | Confidence |
|----------|---------|------------|
| `0x0A` | Battery temperature, degrees C (`battery_temperature()`); the only temperature the console reports | 3dbrew I2C registers |
| `0x0B` | Battery charge percentage, 0-100 | well established (`MCUHWC_GetBatteryLevel` reads this) |
| `0x0C` | The percentage's fraction, /256 (`battery_tenths()` adds it) | 3dbrew I2C registers |
| `0x0D` | System voltage on the load side, raw x 5/256 V (`battery_millivolts()`) | 3dbrew I2C registers |
| `0x0F` | Power / charger flags | register is right; **the charging bit is not**, see below |
| `0x30`..`0x36` | RTC: sec, min, hour, weekday, day, month, year, all BCD | confirmed on hardware |
| `0x20` | Power control: bit 0 powers off, bit 2 reboots | bits from GodMode9; power-off confirmed on hardware |
| `0x22` | LCD power: bit 0 turns both screens off, bit 1 powers them, bits 3 and 5 the two backlights | bit 0 before every power-off, as GodMode9 does; 0x02 then 0x28 when the firm powers the screens (below), as Luma3DS does |

The RTC layout is not a guess: the crash handler's power-off countdown already
depends on `0x30` counting seconds, and that works on a real console.

Year is stored as an offset from 2000. Some fields carry flag bits above their
BCD digits (the hour register can hold a 12/24-hour selector), so `rtc_read()`
masks each field before decoding: `0x3F` for hours and day, `0x1F` for month,
`0x07` for weekday, `0x7F` for seconds and minutes.

`rtc_read()` also range-checks the decoded result and returns 0 if it cannot be
a real date. A dead or half-initialised MCU tends to return all `0x00` or all
`0xFF`, and it is much better to show `--:--` than a convincing but wrong clock.

## The charging bit

`MCU_STATUS_CHARGING` in `src/power.c` is currently `1 << 4` of register `0x0F`.
That the register holds the power flags is documented; *which* bit means "charger
attached" is not, in any source I could confirm.

It is deliberately isolated as a single `#define` so it is a one-line change.
On a New 3DS the pill follows the charger (2026-10-04).

**To verify:** watch the battery pill in the top-right of the home menu. It turns
green while charging. Plug the charger in and out; if the colour does not
follow, the bit is wrong. `power_status_raw()` returns the whole register if you
want to compare its value with and without the charger attached; the bit that
differs is the right one.

Everything else about the battery is unaffected if this bit is wrong: the
percentage, the fill width and the low warning do not depend on it.

## Power off and reboot

`power_shutdown()` and `power_reboot()` turn the screens off through `0x22`,
drain the ARM9 write buffer, then write bit 0 or bit 2 of `0x20` and wait for
the power to go. The screens go off first because the MCU can hang otherwise.
Neither function returns.

The Home Menu's power icon (after asking), its old-core prompt and the Aurora
Menu's Power Off (L + Down + Select, [`amenu.md`](amenu.md)) use
`power_shutdown()`,
and the terminal's `shutdown`, `poweroff`, `reboot` and `systemctl
poweroff|reboot` use both. The crash handler keeps its own copy of the
power-off sequence in `src/os/crash.c`, so a fault never depends on more code
than it has to.

Inside an app the Aurora Menu runs on the ARM11 core, so from core 118
`src/power.c` and `src/i2c.c` are compiled a second time for the core
(`build/os_power11.o`, `build/os_i2c11.o`) and the core calls the same
`power_shutdown()`. The drain instruction is a data synchronisation barrier on
the ARM11. A change to either file changes the core, so it needs an
`AUDIO_CORE_VERSION` bump.

### The Power button (Beta 8)

The Home Menu reads the Power button itself: every 16 passes of its loop,
`mcu_power_pressed()` (`src/os/HomeMenu.c`) reads the MCU's four interrupt
bytes at `0x10` and looks at bit 0. One press shows the same "Turn off the
console?" question as the power icon; a second press within 300 ms (and at
least 35 ms after the first) opens the Aurora Menu instead. The first read at
start-up throws away a press left over from boot. Only the Home Menu does
this; other screens and apps do not react to the button.

### The notification LED (Beta 8)

`power_set_led(r, g, b)` in `src/power.c` writes a 100-byte pattern to MCU
register `0x2D`: no delay or smoothing, a loop delay of 0xFF (stay on), then
32 identical steps for each of red, green and blue, so the LED holds one
colour (0, 0, 0 turns it off). It needed `I2C_writeRegBuf()`, a multi-byte
write added to `src/i2c.c`. Aurora Menu plugins reach it through
`set_led_color`, and the camera turns it white while it runs
([`camera.md`](camera.md)); the camera also writes the camera LED register,
`0x2B`. A plugin colour set while the camera runs replaces the white until
the camera stops, which turns the LED off.

## Closing the lid

Closing the shell turns both backlights off and holds the OS where it reads
the buttons; opening it brings the light and the input back. It is a pause,
not the console's sleep mode: the LCDs stay powered, both CPUs keep running
(the ARM9 in a busy-wait loop), sound keeps playing (except the Home Menu's
song, which stops and restarts when the lid opens), the Wi-Fi chip is left
as it is, and the framebuffers are kept as they were. Added by PR 29
(2026-10-24, core 120); its author reports that it works on a console, and no
other result is recorded here.

The lid sensor is GPIO1 bit 2 (`0x10147000`, 3dbrew's "Shell closed"),
which reads 1 while the shell is closed. Both CPUs read it:

* **The ARM11 core** (`core11_sleep_poll()` in `src/os/Core11.c`) checks it
  every 32,768 passes of its command loop, about every 100-150 ms depending
  on the clock, and on every button read of the in-app system menu. On a
  close it remembers both panels' PWM duty and writes 0. On an open it puts
  back the duties of the brightness level in use (`backlight11_refresh()`),
  or the remembered ones if no level was ever sent. While closed,
  `backlight11_refresh()` changes nothing, so a brightness command or a 2D/3D
  switch is applied at the next open. The core goes on taking commands. It
  does not look at the lid while it runs a long command (a Wi-Fi join, an
  HTTP exchange, an `AUDIO_CMD_RUN11` job), so the light goes off when that
  command ends.
* **The ARM9** (`include/lid.h`): `aurora_lid_wait_open()` spins in steps
  of 60,000 `nop`s until the lid opens. `get_keys()` in
  `src/os/os_main.c` calls it, so every OS screen stops at its next button
  read; so do long jobs whose cancel check reads the buttons (a file copy,
  an aShop download between pieces, a terminal command). Whichever
  `get_keys()` call waited sets a flag that the next `get_keys_down()` acts
  on: it returns nothing and takes the buttons still held as already
  pressed, so the hand that opens the console cannot press A by accident.
  The OS's animations cap each frame's step, so they carry on smoothly.
* **Apps** get the same wait from their runtime. The C SDK (1.3) waits in
  `pad()` (`sdk/runtime/app_hid.c`, under every `hid_` read and so every
  `app_loop()`) and in `app_wait_ticks()` (`sdk/runtime/app_sys.c`, behind
  `sys_sleep()`, `sleep()`, `usleep()` and `nanosleep()`). The Auric runtime
  waits in `aur_check_home()`, which every built-in calls, and in its button
  read. Both stop the app's clock meanwhile: `app_ticks64()` (so
  `sys_millis()`, `sys_micros()`, `clock()`, the frame pacing, `app_fps()`
  and the SDK's waits) and Auric's `millis()` leave the closed time out, so
  a game resumes where it was instead of seeing one huge frame. The SDK's
  wait keeps reading the timer, so it sees the 32-bit count wrap however
  long the lid stays shut. Wall-clock time (`time()`, `gettimeofday()`,
  the RTC) is not affected. Buttons held as the lid opens are not new
  presses in either runtime. An app built before this change keeps running
  behind the dark screens; so does code that never reads the buttons or
  waits through the runtime. Every app in this tree (`output/apps`,
  `Games/Tetris.BIN`) was rebuilt with it on 2026-10-24.

The firm's launcher does not watch the lid.

## Screen brightness

Each panel's LCD block (`0x10202200` top, `0x10202A00` bottom; 3dbrew "LCD
Registers") holds the backlight: `+0x40` is the PWM duty (bits 0-9, 0 turns
the light off) and `+0x44` the period minus one (bits 0-9) with bit 16 the
enable; boot code and libn3ds set `0x1023E`, a period of 575. Bit 0 of `+0x00`
turns on ABL, the adaptive backlight, which moves the duty with the picture.
The ARM9 data-aborts on that block, so the ARM11 core does the work:
`audio_set_brightness(level)` (`src/os/Audio9.c`) waits for a pending GPU
present, then posts `AUDIO_CMD_BRIGHTNESS` (14) with a level from 0 to 4.

From core 119, `backlight11_set()` in `src/os/Core11.c`:

1. turns ABL off on both panels, as libn3ds does "for steady PWM output",
   since a set level would not hold with it on;
2. enables the PWM with the usual period if bit 16 is clear;
3. writes the duty for that level and panel, scaled to the period found.

The duties come from libn3ds's default calibration (launch-day Old 3DS): the
3DS's five steps are 20, 43, 73, 95 and 117 cd/m2, and a quadratic per panel
turns them into PWM.

| Level | Top (2D) | Top (3D) | Bottom |
|-------|----------|----------|--------|
| 1 / 5 | 15 | 36 | 32 |
| 2 / 5 | 33 | 80 | 71 |
| 3 / 5 | 57 | 140 | 123 |
| 4 / 5 | 75 | 187 | 162 |
| 5 / 5 | 94 | 237 | 203 |

The top panel needs less drive than the bottom one in 2D and more behind the
parallax barrier, so `stereo11_mode()` calls `backlight11_refresh()` when the
top screen goes in or out of 3D. Core 117 and 118 wrote 20, 43, 73, 95 or 117
(the luminance itself) to both panels and left ABL as it was. After every
change the core copies the top flags, the top duty, the top PWM register and
the bottom duty into `AudioCtrl.diag4` to `diag7`.

**Settings > Brightness**: A opens the screen. Five bars on the bottom screen
and "N / 5" on the top; Left/Right (also Up/Down or the circle pad), or a tap
on a bar, changes the level at once. A saves it in `SD:\Aurora\USER.dat` at
offset 51, B puts the old level back. The top screen's last line shows the
duties the core read back ("Backlight PWM 75 / 162", plus "ABL on" if the bit
did not clear), which tells a level that did not reach the panel from one
that did. Left/Right on the Settings row itself also steps the level and
saves it. At boot `os_main()` sends the saved level, or level 3 ("4 / 5")
for a file without one. The byte is read only from
`USER_DAT_VERSION` 3 files: older ones have a zero there, which would be the
darkest level. The firm has no brightness setting: its ARM9 cannot reach
the backlight either, and the row that only stored a number was removed.

The Aurora Menu's Brightness row changes the same level; the OS saves it
too ([`amenu.md`](amenu.md)).

## Full power

From core 124 a New 3DS or New 2DS XL runs at its full clock from boot: 804 MHz on
a retail console (536 MHz on the LGR1 prototype), with the 2 MB L2 cache on.
`os_main()` asks as soon as `USER.dat` is read, and again after every HOME return,
in case an app put the clock back. Settings > Full power turns it off and on at
once and saves it in `USER.dat` byte 53 (`USER_DAT_POWER`, 1 for off, so older
files read as on). Beta 8 adds byte 54 (`USER_DAT_CAMERA`, Settings > Camera,
[`camera.md`](camera.md)) and byte 55 (`USER_DAT_AUTOBOOT`, Settings >
Autoboot, read by the firm; see "Autoboot" below); both read as 0 (off) in
older files. Off, a New model runs at the 268 MHz of an Old 3DS without its
L2 cache. An Old 3DS has nothing to switch, and the row shows `---`.

Horizon's Home Menu also runs at 804 MHz, but Aurora's ARM11 polls and never
sleeps, so expect more heat and less battery than Horizon gives at the same clock.
The drawing is the ARM9's, which keeps its 134 MHz, so the menus move about as
they did: the gain is in what the ARM11 does.

Holding SELECT at boot leaves it off for that boot, as it does the caches.

Works on the maintainer's New 3DS (2026-11-02), along with everything else they
tried: `systemctl status core11` and `cores`, Wi-Fi, and the switch.

## Autoboot (Beta 8)

**Settings > Autoboot** in the AuroraOS Home Menu (off by default) saves byte
55 of `USER.dat`. The firm (`src/main.c`, `Aurora.firm`) reads it at start
(`read_autoboot_flag()`,
up to four tries to mount the card): when it is on, the firm shows only the
Aurora logo on a black top screen and starts `AURORAOS.BIN` without its menu
or progress screen (`boot_aurora_ex(1)`). Holding **A** through the first
~350 ms opens the menu instead, while a short A press (from a chainloader
such as Luma3DS's menu) still autoboots. If the boot fails, the error screen
comes up and B goes to the menu.

The firm's menu itself was redrawn in the Home Menu's style: three tiles
(Start, Power, Settings) with a preview of the choice on the top screen, using
the asset pack's icons and fonts when `SD:/Aurora/assets.pak` loads. Its
errors now say what went wrong in a sentence ("SD Card Not Found", "AuroraOS
Not Found", "Couldn't Start AuroraOS") and **START** shows the details (stage,
FatFs code, sizes and addresses). The SD card and FatFs tests that START and
SELECT used to open are no longer reachable (`ui_sd_test()` and
`ui_fs_test()` are still in the file).

### Starting Aurora with Power alone

If the console uses [boot9strap](https://github.com/SciresM/boot9strap#boot9strap),
it loads `boot.firm` from the root of the SD card. Setting AuroraOS's Autoboot
option also skips Aurora's own startup menu once `Aurora.firm` is loaded.

1. Start AuroraOS through Luma3DS first. In the AuroraOS Home Menu, open
   **Settings**, turn **Autoboot** on, then shut down the console.
2. On a computer, back up the SD card's existing `boot.firm` so you can
   restore Luma3DS.
3. Copy `Aurora.firm` to the root of the card as `boot.firm`. Keep
   `AURORAOS.BIN` at the root alongside it.
4. Reinsert the card and press **POWER**.

If Aurora fails to start, or you want to return to the regular 3DS HOME Menu,
restore Luma3DS's original file to `SD:/boot.firm` on a computer. This setup
only changes files on the SD card.

## The firm's frames and animations

Until 2026-11-27 the firm drew straight into the framebuffers the panels were
showing, with the ARM9's caches off as every loader leaves them, so each
redraw could be watched line by line. Now (`src/fx.c`, `include/fx.h`):

1. `fx_init()` turns the ARM9's protection unit and caches on with Luma3DS's
   region table (`fx_mpu_on()` in `src/arm9_jump.s`; FCRAM, ARM9 RAM and the
   boot ROM cached), plus write buffering for VRAM. Holding **SELECT** as the
   firm starts leaves them off, as it does in the OS. The firm's waits were
   nop loops timed with the caches off; `delay()` is now timed by ARM9
   timers 0 and 1 for the same lengths (7000 "cycles" a millisecond).
2. Drawing goes to the FCRAM backbuffers (`VRAM_TOP_BACK`, `VRAM_BOT_BACK`).
   `fx_present()` copies a backbuffer into a framebuffer the panel is not
   showing, the third of A/B/C that is neither shown nor shown before it (as
   the OS's core does it), and asks the firm's ARM11 for it in
   `SCREEN11_FLIP` (`0x1FF80008`).
3. The firm's ARM11 no longer only waits for the OS: `screen11_serve()`
   (`src/screen11.c`) watches for those requests and switches the panel in
   the next vertical blank, both panels' blanks watched together, then
   echoes the request in `SCREEN11_FLIPPED` (`0x1FF8000C`). A blank is the
   display interrupt pending in the GIC (the method the OS uses on the New
   3DS) or, if that never comes, the controller's vblank flag; with neither,
   flips are done at once. A method is dropped after 300,000 polls (at least
   three frames, under a second). If the ARM11 does not answer for 5 s, the
   ARM9 copies every frame into all three framebuffers from then on.
4. Before the OS starts, `fx_handoff()` puts both panels back on A with the
   last frame, leaves no request pending and puts back Luma3DS's write
   buffering; `aurora_jump_arm9()` cleans the cache and turns the protection
   unit and caches off, so the OS starts as it always has. An ARM11 payload
   in `AURORAOS.BIN` (none today) is cleaned out of the cache before its
   entry point goes in the mailbox.

The animations, all timed by the clock rather than by frames: the menu fades
in as its bar drops and the tiles rise one after another; the highlight
slides between tiles, lifting the tile under it, with its colour blending
between the tiles' and a slow glow; the top preview slides like a carousel;
a chosen tile is pushed in; screens push each other sideways (Settings, the
wipe, back, and the boot card when Start is chosen); Power Off and the
restart after a wipe fade to black. Autoboot draws only the logo and adds no
wait.

## Wiping Aurora

**Settings > Wipe Aurora** in the firm's menu (`run_settings()` and
`confirm_wipe()` in `src/main.c`, `src/wipe.c`) removes Aurora from the
console:

1. The top screen lists what goes: `SD:/Aurora` (apps, saves, settings,
   themes, the asset pack), `SD:/AURORAOS.BIN` and the firm's own file. That
   is the path its loader passed (`loader_firm_path()`, the same one System
   Update uses), or `/luma/payloads/Aurora.firm` when the loader passed none.
2. **L + R + Y** must be held for 3 seconds; a meter fills, each key's cap
   lights while held, and letting go drains the meter three times as fast.
   Keys already held as the screen opens do not count until one is let go.
   **B** cancels.
3. It deletes the `Aurora` folder (each folder emptied while it is read, as
   FatFs's `delete_node()` example does it, read-only items made writable
   first), then `AURORAOS.BIN`, then the firm file, with the count and the
   current path on the bottom screen. Anything already missing counts as
   done.
4. When all three are done it shows "Aurora was removed", fades out and
   restarts the console (`power_reboot()`, MCU register `0x20` bit 2). If
   the firm file was not there, it says so and restarts on **A**.

An error stops it at that step and names the item and the FatFs error;
the steps after it are left undone (so the firm stays to try again), and
**B** goes back to Settings. The firm's FatFs build has `FF_USE_CHMOD` on for
the read-only bit (`include/ffconf.h`, shared with the OS).

The firm's key reading also had a bug: `get_keys()` masked the pad with
`0x3FF`, which drops X and Y, so the loader's "Y: Start Backup" could never
be pressed. It reads all twelve bits now, as the OS does.

Rendered on the PC with a harness that runs `main.c`, `fx.c`, `wipe.c`,
`screen.c` and `assets.c` against an emulated ARM11 and a folder for the
card (the wipe deleted exactly the three targets); not yet run on a console.

## Starting the firm from any loader

(Since System Update the firm also keeps the path it was started from, for the
OS to replace that file, and offers the backup when `AURORAOS.BIN` will not
start; see [`update.md`](update.md), "The firm's path" and "Safety".)

Until Beta 8 the firm drew into VRAM and left the screens to the loader, so it
showed only when Luma3DS's chainloader menu had already turned them on with
its framebuffers at Aurora's addresses (`0x18300000` top, `0x18346500`
bottom). fastboot3DS turns the LCDs and the GPU off before it starts a FIRM
that does not ask for screen init (issue #36: a black screen), Luma3DS does not
turn them on for a hotkey payload that does not ask, and GodMode9 keeps its own
bottom framebuffer elsewhere. Now:

1. The FIRM header asks for screen init (firmtool `-i`, bit 0 of byte `0x10`),
   so Luma3DS, boot9strap and fastboot3DS hand over with the screens on.
2. The firm's ARM11 runs `screen11_setup()` (`src/screen11.c`, from
   `src/arm11_start.s`) before it waits for the OS. It points both display
   controllers at Aurora's framebuffers in BGR8 and clears them. A GPU
   clock register (`0x10400004`) that reads `0x100`, the value fastboot3DS
   sets for the display alone, becomes `0x70100`, which libn3ds sets before
   the 3D engine runs; any other value is left alone.
3. If the GPU block was off (`PDN_GPU_CNT` at `0x10141200` reads 1 in its low
   byte, the test Luma3DS uses), it resets the block first and sets both
   display controllers up from scratch with Luma3DS's values (backlight
   `0x39` until the OS sets its own).
4. It reports in `SCREEN11_STATE`, the second word of its image (`0x1FF80004`,
   `include/screen11.h`; the third and fourth are the present words, see
   "The firm's frames and animations"). The loader copies the image before
   either CPU starts, so the words start at 0 whatever was in memory. The ARM9
   (`screens_ready()` in `src/main.c`) waits for it, up to about 0.5 s,
   before its first frame. After a cold setup it also powers the panels over
   I2C, in Luma3DS's order: each LCD controller (`I2C_DEV_LCD_TOP` and
   `I2C_DEV_LCD_BOT`, bus 1 at `0x2C` and `0x2E`) out of reset and on, then
   MCU `0x22` = `0x02` (LCDs) and `0x28` (backlights).

The OS needs nothing new: it takes the panels as the firm leaves them, as it
always took Luma3DS's. None of this has run on a console yet (fastboot3DS,
GodMode9, a Luma3DS hotkey, or the cold setup).

## What the UI shows

The top status bar (`status_bar_draw()` in `src/os/StatusBar.c`, shared by the
Home Menu and the setup wizard) shows the clock, the date, the model tag, the
Wi-Fi and grid indicators, the charge percentage, and a battery pill whose fill
is proportional to charge. The fill is green while charging, red at 15% or
below, and the accent colour otherwise. Without the asset pack it falls back to
the 8x8 font and drawn indicators.

The clock is kept live from the home-menu loop: the MCU is sampled periodically
rather than every frame (it is a slow bus), and the bar is only repainted when
the displayed minute actually changes, which, with the GPU doing the present,
costs one blit a minute.

## Console model

Which console Aurora is running on comes from `CFG11_SOCINFO` (`0x10140FFC`).
Bit 0 is set on every retail unit; **bit 1 is set on the New 3DS family**, which
is the bit that matters. `src/model.c` / `include/model.h` wrap it, and the home
menu's status bar shows an **N** on a New model and nothing on an Old one.
Text names the family: "New 3DS/2DS" or "Old 3DS/2DS" (About, `systemctl`,
the clock-switch messages), since the bit cannot tell a 2DS from a 3DS.

That register is ARM11 config space, so the ARM9 cannot read it directly. The
ARM11 core samples it once at start-up into `AudioCtrl.socinfo` and the ARM9
reads it from there. Reading it on the ARM9 would be a single instruction, but
that side has already been seen to data-abort on ARM11 peripheral registers, and
a fault during boot is a far worse failure than a missing indicator.

Two consequences follow from where it comes from:

* The model is only known once `audio_boot()` has brought the ARM11 up. That
  happens before anything is drawn, so the status bar always has it.
* If that core never starts, `socinfo` stays zero and the model reads as Old.
  That is the safe default, because it only suppresses an indicator.

**Not verified on hardware.** The bit assignment is the one bare-metal 3DS
projects use, but it has not been checked on a real New 3DS here. If the letter
is wrong, `aurora_socinfo()` returns the raw register so the actual value can be
read out.

## The About page

**Settings > About** shows the version, the model, the battery, the free space
on the card and the licence. The free space starts as "..." and is filled in
when it is known: on a card whose FAT32 information sector holds no valid
count, FatFs has to read the whole allocation table, which used to freeze the page
for seconds on a large card. Since PR 21 the page keeps the card mounted
while it is open and calls `f_getfree_step()` (added to `src/ff.c` and
`include/ff.h`, beside FatFs's own `f_getfree()`) once per loop pass, for at
most four FAT sectors, so B and More Info answer at once; the count is cached
in the mounted volume when it completes. Its **More Info** button opens a page laid out like
the stock System Settings, with the version, a software-update line that says
updates are supported (Settings > System Update; [`update.md`](update.md)), the eMMC CID and the device; the bottom screen credits the team
and LeweckBanana, who made the Home Menu's song, with their faces from the
asset pack (`PEOPLE` and `PEOPLE_LATE` in `tools/mkassets.py`).

Two of those rows are limited by what a bare-metal ARM9 can see:

* **The printed serial number cannot be read.** It lives in `SecureInfo_A` in
  CTRNAND, which is encrypted with per-console keys Aurora does not have, so the
  row shows the **eMMC CID** instead: the internal storage's own identification,
  which is readable and unique to the console.
* **Device** is New or Old only. The XL and 2DS variants are recorded in the
  same encrypted NAND, while `CFG11_SOCINFO` only separates the families.

`sdmmc_nand_cid()` in `src/sdmmc.c` reads the CID. The eMMC is device 1 on the
controller the SD card uses, and nothing else in Aurora touches it, so the read
takes it through identification only (CMD0, CMD1 until it reports ready, then
CMD2 for the CID) and leaves it there. The controller is pointed back at the SD
card afterwards, and every SD transfer retargets it anyway, so a card read is
unaffected. The CID is kept after the first read, which costs a few
milliseconds. The bytes are shown in the order GodMode9 prints them, so the two
can be compared directly.

## Clock offset

Aurora reads the hardware RTC and never writes it: the only MCU registers it
writes are `0x20` and `0x22`, to power off. The 3DS's own software never sets
the RTC from System Settings either. It keeps an *offset* in its encrypted
configuration and shows `RTC + offset`, so the raw RTC can be hours away from
the time the 3DS menu shows. An RTC that runs on UTC, for example, reads four
hours ahead of US Eastern Daylight Time.

Aurora cannot read that offset, so it keeps its own. **Settings > Clock** shows
the time with Hour and Minute boxes: Up and Down change the focused box, Left
and Right move between them, X goes back to the raw RTC, A keeps the change and
B drops it. The change shows in the status bar at once. It is stored in
`SD:\Aurora\USER.dat` at offset 49 as minutes (little-endian int16, zero in
older files), wraps to between 12 hours behind and 14 ahead, and is applied
inside `rtc_read()` (`g_rtc_offset`, carried through the day, month and year),
so the status bar, the terminal's `date` and screenshot names all agree. The
RTC itself, and with it the 3DS's own clock, is left as it was.
