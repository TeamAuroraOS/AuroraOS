# Wi-Fi: status, architecture, and technical notes

## Status

**Core v168 keeps the connection up by itself (2026-12-26, by Cracky; built and
PC-tested here, not yet confirmed on a console).** It renews the DHCP lease, comes
back after the router drops it, keeps TCP data that arrives out of order, and gives
slow chips and routers more time while joining. See *Staying connected, from core
168*.

**Wi-Fi works (2026-10-03, New 3DS).** AuroraOS joins open and WPA2-PSK
networks from Settings > Wi-Fi, gets an address over DHCP, and the terminal's
`ping` reaches names on the internet. On core v112 a WPA2/WPA3 home router
took the first RSN element form (capabilities `0x0000`), both keys went in,
DHCP gave an address and the router answered 4 pings of 4 in 48 ms.

**The firmware copies itself (2026-10-03; works on hardware, 2026-10-04).**
When the firmware is missing from the SD card, Settings > Wi-Fi offers to copy
it from the console's own NWM module, read from the system NAND after a button
code, so no PC is needed (see *Copying the firmware on the console*). The
setup wizard's Network step leads to the same screen, and Settings > Wi-Fi
and the copy speak English, Spanish, French and Portuguese.

**Apps reach the network (2026-10-08; Auric's net example works on a New
3DS).** Auric
and C apps join the saved network, look up names, ping and make HTTP
requests and downloads through the same core operations, with the ARM9
side in `src/os/AppNet.c` (see *Apps on the network*).

**Core v121 keeps a TCP connection open for the ARM9 (2026-10-28, for
HTTPS; PC-tested, then reported working on the maintainer's console on
2026-11-01).** A new network operation,
`WIFI_NETOP_TCP`, holds one connection for as long as the ARM9 wants it, with
the bytes going through two rings in shared FCRAM (see *A connection the ARM9
drives*). The ARM9 runs TLS over it (`src/os/Tls.c`, BearSSL), so the
account, aShop, apps and the terminal's `curl` speak HTTPS; the crypto stays
on the ARM9, whose caches are on, while the core, which runs uncached, only
moves bytes. `docs/tls.md` has the TLS side.

**Core v115 reads frames faster in network operations (2026-10-08, works on
a New 3DS at about 160 KB/s).** Every received frame used to be read a byte per CMD52
at the 523 kHz identification clock, about 0.3 s for a full one, which held
aShop's downloads to about 4 KB a second. Network operations now read a
128-byte block per CMD53 on the fastest clock the bus takes, up to 16.8 MHz,
and the HTTP reply buffer grew from 8 KB to 1020 KB (960 KB since core 127)
so aShop can ask for large pieces (see *The bus in network operations*). The boot and the join
are unchanged.

**Core v114 speaks TCP, and it works on hardware (New 3DS, 2026-10-04).** A new
network operation, `WIFI_NETOP_HTTP`, makes one HTTP exchange over a TCP
connection inside a single command: connect, send the request, collect the
reply, close (see *Staying joined*). The TCP client in `Net11.c` is small (one
connection, in-order data, retransmission from 1 s doubling to 4 s). It passed
a PC test against a simulated server and a lossy link first. Aurora accounts
use it to link the console (`docs/account.md`), and linking works on a New 3DS
against the live server behind Cloudflare.

**Core v113 drops the debug log.** With everything working, the
`SD:/Aurora/WiFi_Log.txt` writer (`WiFiLog.c`), the Wi-Fi Test's full test
(X), the core's command trace at `0x27D80000` and the values only the log
read (the EEPROM copy, the assert register dump, the firmware checksum, the
controller register snapshot) were removed; a join no longer spends about
0.4 s reading the EEPROM copy back. The logs quoted below are from before.
The removed code was never committed; a copy is in `exclude/wifi-log-removed/`.

**Core v112 (2026-10-03) joins WPA2 networks.**
WPA2-PSK with AES (CCMP) is done on the console: the ARM9 makes the PMK from
the password, the core runs the EAPOL-Key 4-way handshake and group rekeys,
and installs the keys in the firmware (see *WPA2-PSK*). In Settings > Wi-Fi a
secured network now asks for its password and connects; WPA3-only, enterprise
(802.1X), WEP and old WPA networks are tagged and refused with a reason. The
crypto passes the standards' test vectors, and the handshake passes a PC test
against an access point built from the standard, checked again with Python's
own `hashlib`. Two things only hardware can tell: which RSN element the
firmware puts in its association request (three forms are tried, see below),
and whether it takes the keys as sent.

**Core v111 ping works on hardware (2026-10-03,
`WiFi_Log_With_Ping.txt`):** with the beacon reports off, the router answers
in about 48 ms (from 0.9 s), and the terminal's `ping` works.

**Core v110 joined a network on hardware (2026-10-03, `WiFi_Log_5.txt`).**
From Settings > Wi-Fi the New 3DS joined an open phone hotspot on its first
`WMI_CONNECT` (pinned to the BSSID, 2442 MHz, -23 dBm), got `10.48.199.94`
over DHCP on the second DISCOVER, learnt the router's MAC with ARP and had 3
of 4 pings to it answered. The replies took 0.9 to 1 s: the BSS filter the
scan sets (every beacon) was still on, so each of the network's ten beacons a
second came up as a 277-byte `BSSINFO`, and reading one a byte at a time
takes about 90 ms, so a reply queued behind several of them.

**Core v111 (2026-10-03, works on hardware)** turns the filter off
(`NONE_BSS_FILTER`) as soon as the join succeeds, keeps the join up when asked
to (`WIFI_OPT_STAY`), and adds `AUDIO_CMD_WIFI_NET`: DNS look-ups and pings to
any address over that link. The terminal's `ping` uses it (see *Staying
joined: the terminal's network*), and Settings > Wi-Fi joins now stay up.

**Core v110 (2026-10-03) joins open networks.**
Settings > Wi-Fi searches, lists the networks with signal and lock, and
joins an open one when it is picked: the core scans, sends `WMI_CONNECT` the
way Octoblimp's port found to work, then asks for an address over DHCP, finds
the router with ARP and pings it four times, and leaves (see *Joining a
network*). A secured network's password can be typed and is saved, but
joining one needs WPA2, which is not written yet. Each join writes
`WiFi_Log.txt`, and the full test (X) adds a join of the saved network as its
fifth run. The IP stack and the join logic pass host tests; whether the
firmware takes our data frames is the open question.

As of core v109 (2026-10-03). **The firmware runs, talks WMI and scans.**
On core v108 three scans in a row completed (`SCAN_COMPLETE`, status 0) with
no firmware assert, and the best listed six networks with channel, signal,
BSSID, security and name. On core v105 the New 3DS booted the NWM firmware, connected the WMI
control service and received `WMI_READY` with the console's MAC address
(`04:03:D6:06:AC:CF`, which the console's own settings confirm, and which the
firmware's EEPROM copy holds too, checksum valid), firmware version
`0x230000EB`. On core v107 its scan reported a real access point (a secured
network on channel 3, -68 dBm) as a `BSSINFO` event.

**The assert during the scan (v107) is understood.** About 57 ms after
`START_SCAN` the v107 firmware raised counter 0, its debug (assert) interrupt,
and went quiet. That build connected only the WMI control service and scanned
actively. On v108, connecting the four WMI data services (BE, BK, VI, VO), as
NWM, ath6kl and Octoblimp's port all do, stopped it; so did a passive scan
without them. An active scan sends probe requests, and the firmware evidently
needs the data endpoints set up to transmit.

**Events on the data endpoints.** The v108 log also showed the firmware
sending a `BSSINFO` event (a 575-byte probe response) on data endpoint 2, behind
NWM's two-byte data prefix (RSSI, then info `0x80`: bits 7:6 = 2, the type
ath6kl calls ACL and drops). Core v109 takes such frames as WMI events, which
is why its active scans should report more networks.

Also settled by the v107 log: the `stub_data` re-write after the LZ stream is
not needed (preset 16 reaches WMI too); restoring the SoC registers before
`BMI_DONE` breaks the boot like a missing patch does (preset 1, so
`LOCAL_SCRATCH` bit 3 has to stay set); and `Main.type1` with the database
dies at once after `BMI_DONE` (the patch is relocated for `Main.type4`).

**The v106 crash.** The test screen built each line in a 48-byte buffer, and
WifiShared holds whatever FCRAM held until a core writes it; after a power-on
those values printed as long digit strings that ran past the buffer and over
the saved registers (the crash dump showed ASCII digits in R6, R7 and R11). The
buffer now fits the longest line any values make, `draw_char` stops at the
right edge of its buffer instead of writing into the next one, and the core
zeroes WifiShared when it starts.

**What made the difference: the firmware patch.** Only preset 0 got past
HTC_READY. With every other preset the chip stopped answering every command,
even CCCR reads, within microseconds of the host reading HTC_READY: the firmware
failed and the chip reset. Preset 0 is the only one that, after the main image,
writes `DATABASE.BIN` to `0x53FE18` and points `hi_dset_list_head` (HI + 0x18)
at it. That blob is an AR6K DataSet list with a BDIFF patch stream for the
firmware, relocated for exactly that address; Octoblimp's port found that
without the registration the firmware "ran unpatched and asserted internally".
The Linux port's finish, which the other presets copied, skips it. Preset 0 is
now the default, and the full test also runs it without the `stub_data`
rewrite (16) and with the SoC registers restored (1), to see whether either
matters.

**The first log found a compiler bug behind the flaky uploads.** The ARM11
runs with SCTLR.U clear (legacy alignment), where an unaligned halfword or word
access silently goes to the aligned address. GCC, building for ARMv6, assumed
unaligned accesses work: in `wifi_bmi_write_mem()` it merged two byte stores of
the length field into a halfword store at `sp+9`, which landed on `sp+8`, so
byte 10 of every `BMI_WRITE_MEMORY` header kept whatever the stack held. The
v104 log shows it directly: the first stub write went out with length
`0x006E0038` instead of `0x38` (and `0x00300038` on the retry), the chip waited
for megabytes that never came and granted no further credit. Whether an upload
worked depended on one stale stack byte, which any code change could move. That
fits every "stuck in STUB" run from v89 to v95, so the causes recorded for those
(DATA32 writes, credit polling, sleep) are unproven; v96 worked with the byte at
zero. The same build also read the `WMI_READY` MAC address and firmware version
with unaligned word loads, which would have scrambled them. The ARM11 is now
built with `-mno-unaligned-access` (core v105), and no unaligned access remains
in the core.

The log's timestamps also show that `wifi_ms(n)`, a counted loop on an uncached
core, takes 6 to 8 times `n` ms: the 3 s BMI waits are about 20 s, the 10 ms HTC
poll is about 70 ms and the 2 s HTC windows about 15 s. They were left alone
while the alignment fix was tested by itself; that test passed (v105), so
making them real is on the *Path forward*.

Working on hardware (New 3DS): the chip is powered and reset, enumerated over
SDIO, identified as an Atheros AR6014, register-accessible through CMD52 and
CMD53, and the diagnostic window reads and writes its memory. BMI works, the
NWM firmware uploads (383 sends with preset 0, no missed credit) and starts:
it sets `hi_board_data_initialized` (HI + 0x58), posts `HTC_MSG_READY` (10
credits of 1544 bytes), accepts `HTC_CONNECT_SERVICE` for WMI control
(endpoint 1, messages up to 1538 bytes) and `HTC_SETUP_COMPLETE`, and sends
`WMI_READY`. The whole handshake takes about 0.8 s after `BMI_DONE`.

### How it got here

- **v84 (2026-09-26): first HTC_READY.** Three changes from the Linux 3DS port
  went in together (see *A working reference*): powering the subsystem through
  `CFG11_WIFICNT`, the nocash finish sequence, and `Main.type1`. Type4 reached
  HTC_READY too on the next build, so the image was not the fix.
- **v85 to v88:** the connect-service message went out and the target never
  replied (see *The HTC handshake*).
- **v89 to v95: the upload regressed**, lately stalling in the STUB phase.
  Three causes were found:
  1. v89 wrote the DATA32 block registers (`0x104`/`0x108`) for every CMD53.
     Byte mode, which every BMI send uses, must not touch them; since v93 they
     are written in block mode only.
  2. `COUNT_DEC` (`0x450`) takes a credit on every access. v91 polled it more
     often and v94 read it as four separate bytes (ath6kl's 4-byte read is a
     single access), and both took credits the target had just granted.
  3. nocash's finish clears `SYSTEM_SLEEP` (`0x40C4`) bit 0 to "restore" it,
     but the ROM already runs with sleep disabled (`0x1D`), so it switched
     sleep on. On v95 the chip stopped answering the command right after that
     write (send 375 of 378, CMDTIMEOUT). The earlier "stuck at s N" runs
     were the ARM11 hung inside a single controller access.
- **v96: the upload fixed.** It follows the Linux 3DS port and ath6kl more
  closely:
  - The credit counter is read as one byte per poll, a millisecond apart, for
    up to 3 s (the Linux port's BMI timeout for this chip).
  - No send without a credit, ever (ath6kl's rule). A missing credit, a
    refused transfer or a reply that never comes ends the attempt, and the
    attempt is redone from a cold start: subsystem power off under reset, then
    on.
  - The chip is kept awake at the finish (`0x40C4` bit 0 stays set). Preset
    11 restores nocash's value, which the v84-v88 boots used.
  - A reply is only read once the lookahead says it is there; whatever a reply
    leaves in the mailbox is drained and counted (`x`), and the target-info
    reply is read by its own byte count, so no stale word can shift a later
    reply.
  - A data transfer that fails resets the controller before the next command.
  - 100 ms before the first BMI command (the Linux port's `msleep(100)`).
  - `hb` is the controller access in progress, published before every one, so
    a hang shows where it stopped.

  On hardware it completed the upload on the first attempt and HTC_READY came
  back; the connect write was then refused, as described above.

## Architecture

- The chip is an Atheros AR6014G-AL1C (DWM-W028 module), an Atheros "thin-MAC" SDIO
  part. It is inert until firmware is streamed into its internal SRAM.
- It is driven from the ARM11. The retail NWM sysmodule (title `0004013000002d02`)
  runs on the ARM11 and accesses the Wi-Fi SDIO controller directly. The ARM9 has no
  SDIO or IRQ path to it in 3DS mode. Aurora's Wi-Fi code therefore runs on the ARM11
  side (the same core as audio and touch) and reports back through a shared FCRAM
  block.
- The full bring-up chain is: subsystem power and chip reset, SDIO bus init
  (CMD5/CMD3/CMD7), CCCR register I/O (CMD52), enable I/O function 1, BMI firmware
  upload, the HTC handshake, WMI (READY/REGDOMAIN/BITRATE/SYNC), 802.11 scan and
  associate, WPA2 supplicant, and a TCP/IP stack.
- The upper stack is standard Atheros. The NWM `.code` contains the strings `HTC`,
  `WMI CONTROL`, and `WMI DATA BE/BK/VI/VO`, indicating a BMI, HTC, WMI architecture
  identical to the Linux ath6kl driver. ath6kl is therefore a valid protocol
  reference, and its facts are reimplemented in Aurora's GPL-2.0 Wi-Fi code with
  attribution (see *License and credits*).

## What works: the SDIO stack

The probe runs on the ARM11 (`src/os/WiFi11.c: wifi_probe_run()`), triggered from
Settings, Wi-Fi Test. Results are published to the `WifiShared` block at
`0x233B0000` (`include/wifi.h`) and drawn by `wifitest_draw()` in
`src/os/os_main.c`. Each step publishes a `phase` value so that a bad MMIO access
stalls a phase rather than hanging.

The verified bring-up sequence is:

1. Power: set `CFG11_WIFICNT` (`0x10140180`) bit 0. The chip enumerates and
   answers BMI without it, which is why it went unnoticed for so long.
2. Chip reset: pulse `GPIO_DATA4` (`0x10147028`) bit 0 low, then high. The chip
   stays in hardware reset while the bit is 0, and a full pulse is needed to put
   it back in BMI; it also stops answering once the ARM9 has used the SD
   controller.
3. Controller init: a transcription of `sdmmc.c: sdmmc_controller_init()` and
   `set_target()` against the Wi-Fi base (reset pulse, DATACTL, IRQ masks, OPT
   `0x40E9`, 1-bit bus, `setckl(0x20)`).
4. Enumeration: CMD5 (`IO_SEND_OP_COND`, OCR handshake, ready bit 31), then CMD3 (get
   RCA `0x0001`), then CMD7 (select).
5. CCCR and CMD52: read SDIO revision (`0x11`) and card capability (`0x17`), follow
   the CIS pointer, and parse the `CISTPL_MANFID` tuple. Result: manufacturer
   `0x0271` (Atheros), card `0x0201` (AR6014).
6. Enable I/O function 1: write CCCR `0x02` IOE bit 1, poll CCCR `0x03` IOR bit 1 for
   function-core ready (`IOR = 0x02` verified), set the function 1 block size to 128
   and enable the card interrupt (CCCR `0x04`).
7. HIF registers: read function-1 `0x400..0x40F` (HOST_INT_STATUS and neighbours),
   which returns varied real data, confirming the ath6kl HIF block base is `0x400`.

## Hardware facts and register reference

| Fact | Value |
|------|-------|
| Wi-Fi SDIO controller base | physical `0x1EC22000` = logical `0x10122000` ("controller 2") |
| Register access | 16-bit TMIO/SDHC, same IP family as `src/sdmmc.c` |
| Subsystem power | `CFG11_WIFICNT` (`0x10140180`, u8) bit 0 |
| Chip reset GPIO | `0x10147028` (GPIO_DATA4) bit 0: 0 = reset, 1 = on; no direction register |
| Chip power broker | the MCU over I2C (NWM uses the `mcu::NWM` service) |
| Chip ID | Atheros vendor `0x0271`, device `0x0201` (AR6014), 1 I/O function |
| CCCR SDIO/CCCR revision | `0x11` (1.10 / 1.10) |
| Common CIS | `0x001000` (function 0) |
| Function 1 block size | 128, set through FBR `0x110`/`0x111` before any mailbox access |
| HIF register block | function-1 `0x400` HOST_INT_STATUS, `0x401` CPU, `0x402` ERROR, `0x403` COUNTER_INT, `0x404` MBOX_FRAME, `0x405` RX_LOOKAHEAD_VALID, `0x408..` RX_LOOKAHEAD |
| Error bits (`0x402`) | `0x01` wakeup, `0x02` RX underflow, `0x04` TX overflow; write the bits back to clear |
| Interrupt enables | `0x418..0x41B` (INT_STATUS_ENABLE); ath6kl zeroes all four around the handshake |
| BMI credit | `COUNT_DEC[4]` at `0x450` (`0x440 + 4 * 4`); every read takes a credit |
| Mailbox 0 | function-1 `0x800..0xFFF`; a write ending at `0xFFF` (EOM) completes a message, so sends go to `0x1000 - len` |
| Diagnostic window | data `0x474`, write address `0x478`, read address `0x47C`; writing the address LSB starts the access |
| CMD52 argument | bit 31 R/W, bits 30-28 func, bit 27 RAW, bits 25-9 addr, bits 7-0 data |
| CMD53 command word | `0x0035 \| R5 0x400 \| data 0x800 \| (read ? dir 0x1000)`; 16-bit FIFO (`SD_FIFO 0x30`) driven by STAT1 RXRDY/TXRQ |
| CMD53 modes | byte mode for BMI (DATA16 block length only); block mode adds arg bit 27, the DATA32 pair `0x104`/`0x108` and, as the Linux driver does, the SDIO-command bit `0x4000` |

## A working reference: the Linux 3DS port

In August 2026 a Linux port got this chip working on the same hardware, which
makes it the first end-to-end reference for the layer Aurora is stuck at:

* [`Peugeot205GTI/linux-3DS` PR 3](https://github.com/Peugeot205GTI/linux-3DS/pull/3),
  "Add AR6014 WiFi support": an ath6kl driver that knows the AR6014, plus fixes
  to the 3DS SDHC driver and its SDIO interrupt handling.
* [`Peugeot205GTI/arm9linuxfw` PR 2](https://github.com/Peugeot205GTI/arm9linuxfw/pull/2),
  "Turn on the AR6014 WiFi Card": the ARM9-side power-on.

Both are GPL-2.0, as is Aurora's Wi-Fi code. Three differences from what Aurora
was doing came out of reading them:

**1. The Wi-Fi subsystem has a power register we never touched.** The ARM9
firmware sets `CFG11_WIFICNT` (`0x10140180`) bit 0 as well as clearing
`SDMMCCTL` (`0x10000020`) bit 2, the Wi-Fi SDIO power-off bit. Aurora only
released the reset GPIO at `0x10147028`. Bit 2 is already clear here, because
the SD driver writes `0x340`, but `CFG11_WIFICNT` was never set. `wifi_bringup()`
now sets it before the reset pulse, and the Wi-Fi Test screen shows the value as
`wc`.

**2. The main firmware image.** The Linux container LZ-streams `Main.type1`,
the plain internet firmware. Aurora's boot was written against the ath6kl 3DS
port, which uses `Main.type4` (internet plus Special AP Mode). **L** boots
type1 and **R** type4 on the test screen.

**3. The finish sequence.** nocash's `sdio_bmi_finish`, which the Linux port
follows, restores the two SOC registers the upload changed
(`0x40c4` sleep, `0x180c0` scratch) before `BMI_DONE`, and writes nothing else
to the host-interest area except `HI + 0x6c` = 0x80 and `HI + 0x74` = 0x63.
Aurora's sequence left both registers modified, and after the LZ stream it
re-wrote `stub_data` and the database and set `HI + 0x18`. That turned out to be
the part that matters, the other way round: on hardware only the sequence that
writes the database and sets `HI + 0x18` gets past HTC_READY (see *Status*).
The `stub_data` re-write lands at `0x524C00`, the address the LZ stream just
decompressed the main firmware to, and the boots with it work; preset 16 tests
whether it is needed at all.

These are switchable at runtime, because each test costs a hardware run. The
`WIFI_OPT_*` bits in `include/wifi.h` ride in the command block: bit 0 restores
the SOC registers, bit 1 skips the writes after the LZ stream, bit 2 leaves
the interrupt enables alone, bit 3 lets the chip sleep again at the finish, and
bit 4 skips only the `stub_data` re-write. **Y** on the Wi-Fi Test screen cycles
the preset, shown as `o`:

| `o` | Means |
|-----|-------|
| 0 | the default: after the LZ stream, `stub_data`, the database and `HI + 0x18`; every HTC service; active scan |
| 64 | preset 0 with a passive scan |
| 32 | preset 0 connecting WMI control alone (the v105-v107 behaviour) |
| 16 | preset 0 without the `stub_data` re-write (reaches WMI too) |

Bits 5 and 6 (`WIFI_OPT_CTRL_ONLY`, `WIFI_OPT_PASSIVE`) act after the boot.
On hardware, presets 1 (SoC registers restored), 3, 7 and 11 (the Linux finish
without the database) all stop right after HTC_READY and are no longer
offered.

## The HTC handshake

Once BMI hands over, mailbox 0 carries HTC frames: a 6-byte header (endpoint,
flags, payload length, two control bytes) then the payload. A frame from the
target can carry a trailer of credit and lookahead records, counted inside the
payload length, with its size in the first control byte.

Every transfer is padded to the 128-byte block size in both directions: the
target only releases a frame once a whole block has moved. Reading just the
frame (v85) left the rest of the block in the mailbox, so the next read came
back stale and the write after it overflowed the target's FIFO. Sends are
end-aligned like BMI commands; reads come back a byte at a time with CMD52
(in network operations, a block per CMD53 since core 115).

The handshake is four messages on endpoint 0, all in ath6kl's legacy layout,
which is what this firmware speaks:

| Step | Message | Payload |
|------|---------|---------|
| 1 | HTC_READY, from the target | id 1, credit count, credit size, endpoint count |
| 2 | HTC_CONNECT_SERVICE | id 2, service id `0x0100` (WMI control), flags, meta length |
| 3 | HTC_CONNECT_SERVICE_RESPONSE | id 3, service id, status, endpoint, max message size |
| 4 | HTC_SETUP_COMPLETE | id 4 |

After step 4 the firmware starts WMI and sends `WMI_READY` (`0x1001`) on the
endpoint it just assigned. AR6014 uses the short WMI header, a bare 2-byte
event id with no interface field, and a 12-byte ready event: MAC address, PHY
capability, a reserved byte, and the firmware version.

With the firmware patch registered (preset 0), the first write style, ath6kl's
CMD53 byte mode, is answered: CONNECT_SERVICE_RESPONSE gives endpoint 1, and
WMI_READY follows SETUP_COMPLETE. Before that, every way of writing step 2
failed, because the firmware without its patch had already failed and reset
the chip: the "refused" CMD53s were CMDTIMEOUTs on every command, CCCR reads
included. The write styles below were the search for a transport problem that
was not there; they stay, tried in order, in case a firmware variant needs
another:

| Style | Transfer |
|-------|----------|
| 0 | CMD53 byte mode, one padded block: what ath6kl ends up doing, since the mmc core only uses block mode for more than one block |
| 1 | CMD53 block mode, one block |
| 2 | CMD52, a byte at a time |
| 3 | the bus switched to 4-bit (CCCR 0x07, then the controller), then byte mode |
| 4 | 4-bit, block mode |

## WMI and the scan

NWM's firmware puts a bare u16 id in front of every WMI command and event,
without the `info1` field of ath6kl's `WMI_CMD_HDR` (Octoblimp's port, from
NWM's disassembly; WMI_READY's layout confirms it). Commands go to the WMI
endpoint (1) in one HTC frame each, padded to a block like the control
messages. Each takes one of the 10 credits HTC_READY granted (ath6kl's legacy
HTC gives them all to the service endpoints; endpoint 0's control messages do
not use them), and credit reports in the trailers of incoming frames give them
back. With two or fewer left a frame asks for a report
(`HTC_FLAGS_NEED_CREDIT_UPDATE`). A command is not sent without a credit. On
v107 no credit report came back during a scan.

Before `SETUP_COMPLETE`, core v108 connects the four WMI data services too
(`0x0101`-`0x0104`, best effort, background, video, voice) with ath6kl's
connection flags `0x0005` (reduce credit dribble, threshold one half).

After WMI_READY, the core runs the discovery scan Octoblimp's port found to
work on this firmware, all values theirs:

| Command | Id | Payload |
|---------|----|---------|
| SET_POWER_MODE | 18 | MAX_PERF (2): the firmware's default power save misses frames |
| SET_PROBED_SSID | 10 | slot 1, any SSID |
| SET_SCAN_PARAMS | 8 | periods 0xFFFF, dwell times 0 (target default), short-scan ratio 3, flags 0x2F, 3 probes per SSID |
| SET_CHANNEL_PARAMS | 17 | 802.11g, the 13 channels 2412-2472 MHz (channel 14 is 802.11b only and makes the command fail) |
| SET_BSS_FILTER | 9 | every beacon |
| START_SCAN | 7 | long scan, the same 13 channels listed explicitly (an empty list scans for 13-17 s) |

Results come as `BSSINFO` events (`0x1004`) in NWM's full 16-byte header
(channel in MHz, frame type, SNR, RSSI, BSSID, IE mask), then the beacon or
probe-response body; the SSID is its first information element. The scan ends
with `SCAN_COMPLETE` (`0x100A`). A rejected command comes back as `CMDERROR`
(`0x1005`: command id, error code). Up to 16 networks are kept in
`WifiShared.bss`; frames are now read up to 1664 bytes (a 1538-byte message,
padded). The firmware also sends `REGDOMAIN` (`0x1006`) right after
WMI_READY; on this console its value is `0x80000188`.

**Firmware asserts.** Counter 0 in `COUNTER_INT_STATUS` (`0x403` bit 0) is the
target's debug interrupt (ath6kl's `ATH6KL_TARGET_DEBUG_INTR_MASK`): the
firmware asserted and will not answer WMI again. Every HTC poll checks it; once
it is set the waits end, and Settings > Wi-Fi says the firmware stopped. (The
register dump `hi_failure_state` (HI + 0x04) points to, 60 words through
`AR6002_VTOP`, is what ath6kl's `ar6000_dump_target_assert_info` reads.)

## Joining a network

A boot with `WIFI_OPT_CONNECT` (`0x80`) goes on, after the scan, to join the
network in the request block `WifiReq` at `0x233B8000` (`include/wifi.h`):
magic `WFRQ`, the SSID, and for a password the PMK made from it and a seed
for the SNonce. The ARM9 writes it (`wifi_request()` in `src/os/WiFiJoin.c`)
before posting the boot and wipes it when the core is done
(`wifi_request_clear()`). The password itself never leaves the ARM9, and the
PMK never reaches `WifiShared`.

**Picking the BSS.** While the scan runs, every `BSSINFO` whose SSID matches is
compared, and the strongest is kept (BSSID, channel, signal, capability, and
its security from the RSN element), even when the 16-entry list is full. If
none was seen, the core scans once more. Each network's security is in
`WifiBss.sec`: open, WEP (privacy and no RSN or WPA element), WPA (the old
WPA element only), WPA2 (RSN with PSK and CCMP), WPA3 (SAE without PSK),
802.1X (enterprise), or TKIP (PSK without CCMP). Only open and WPA2 are
joined; anything else stops with `WIFI_CONN_SECURED` and the class as its
detail, as does a WPA2 network with no password given (detail `0xFF`).

**Connecting.** Octoblimp's port found that a plain `WMI_CONNECT` gets
`NO_NETWORK_AVAIL` (disconnect reason 1) from this firmware, and what works is
this order:

| Command | Id | Payload |
|---------|----|---------|
| SET_PROBED_SSID | 10 | slot 0, `SPECIFIC_SSID_FLAG` (1), the SSID |
| SET_SCAN_PARAMS | 8 | the stock values: periods 0, dwell 0, ratio 3, flags 0x2F, 3 probes |
| SET_CHANNEL_PARAMS | 17 | 802.11g, one channel: the network's |
| SET_BSS_FILTER | 9 | every beacon |
| CONNECT | 1 | 52 bytes: infrastructure, open auth, no WPA, no ciphers (`NONE` is 1 in the AR6014 enums), the SSID, channel in MHz, the BSSID, and `ctrl_flags` `CONNECT_PROFILE_MATCH_DONE` (0x08) |

The core waits up to 10 s for `CONNECT` (`0x1002`: channel, BSSID, intervals,
network type) or `DISCONNECT` (`0x1003`: 802.11 status, BSSID, the firmware's
reason). It tries twice like that, then once unpinned (no BSSID, all 13
channels, no flags, the plain connect), each retry after a `WMI_DISCONNECT` to
stop the firmware's own attempt. Our own `DISCONNECT` comes back with reason 3
and is not taken as a failure.

**Data frames.** Out, on the best-effort endpoint, as ath6kl's legacy driver
sends them: NWM's two-byte data prefix (`00 00`: no RSSI, 802.3 data, priority
0), then the frame as 802.3 with an LLC/SNAP header (`AA AA 03 00 00 00` and
the Ethernet type), the length field counting from the LLC header. Each frame
takes a credit from the same pool as WMI commands; the target's credit reports
refill it. In, a frame on a data endpoint whose prefix has data type 0
(info bits 7:6) is 802.3; it is turned back into Ethernet II and handed to the
IP stack. Type 2 frames are WMI events, as before.

**The IP stack** (`src/os/Net11.c`, from the RFCs) is the least that proves
the link: DHCP (DISCOVER, OFFER, REQUEST, ACK; broadcast flag set, client id,
host name `AuroraOS`), ARP (asking for the router, learning its MAC from any
ARP it sends, answering for our own address) and ICMP echo (pinging the router,
answering pings). DHCP is tried four times, 4 s each (six from core 168, every
other one asking for a unicast answer, the REQUEST sent twice); ARP three times;
then four pings, 2 s each (two from core 168 when neither is answered). The round trip includes the 10 ms polling interval and
reading the reply a byte at a time, so it is an upper bound. At the end the
core sends `WMI_DISCONNECT`, so the access point does not keep a station
nobody serves, unless the boot asked to stay (next section).

**Timing.** Joining polls on the private timer, 10 ms a poll, instead of
`wifi_ms`. A join adds about 5 s to the 18 s a boot and scan take when
everything answers, and about 100 s at worst.

The results go to `WifiShared` (`conn_stage` and the fields after it):
`WIFI_CONN_*` for how far it got, the BSS, the last disconnect reason, the
address, mask, router, DNS, lease, the router's MAC, and the pings.

## WPA2-PSK

The console does what wpa_supplicant does for ath6kl: the firmware associates
with the RSN element it builds from the connect command, and the host runs
the EAPOL-Key exchanges over the data path and hands the keys back. The Linux
3DS port gives the AR6014's numbers: auth mode `WPA2_PSK` is 5, cipher `AES`
4 (`TKIP` 3, `NONE` 1), and its `WMI_ADD_CIPHER_KEY` (22) has no MAC address
field: index, cipher, usage (0 pairwise, 1 group), length, 8-byte RSC, the
key in 32 bytes, and the key-op control (`KEY_OP_INIT_VAL`, 3), 45 bytes.

| Step | Where |
|------|-------|
| PMK = PBKDF2-HMAC-SHA1(password, SSID, 4096, 32), or the 64 hex digits themselves | ARM9, `wifi_request()`; about 0.2 s with the caches on |
| `WMI_CONNECT`: auth 5, pairwise AES, group AES or TKIP as the network has it | core, `wifi_join_try()` |
| message 1 -> PTK = PRF-384(PMK, "Pairwise key expansion", addresses and nonces) -> message 2 with our RSN element and the MIC | core, `src/os/Wpa11.c` |
| message 3: ANonce, replay counter and MIC checked, the GTK unwrapped with the KEK (AES key wrap) -> message 4 | `Wpa11.c` |
| 100 ms for message 4 to leave unencrypted, then the pairwise key (TK) and the group key | core, `wifi_wpa_keys()` |
| group message 1 (a rekey) -> new GTK -> group message 2; installed at the next command | `Wpa11.c`, `wifi_net_op()` |

`src/os/Crypto.c` has SHA-1, HMAC, PBKDF2, the 802.11 PRF and AES-128 with
key wrap, built for both CPUs; `src/os/Wpa11.c` is the station side of the
exchanges (key descriptor version 2 only, which a CCMP pairwise cipher
gives). EAPOL frames (type `0x888E`) are taken from the 802.3 data path
before the IP stack sees them.

**The RSN element.** Message 2 has to repeat, byte for byte, the RSN element
the firmware put in its association request, or the access point drops the
station. The CONNECT event does not report the request (this firmware sends
the association response in its place), so the core builds the element: PSK,
CCMP pairwise and the network's group cipher, with RSN capabilities `0x0000`
first, then `0x000C` (16 PTKSA replay counters), then none. An access point
that takes message 2's MIC but not its element drops the station at once
(hostapd: reason 2); that moves to the next form. `WifiShared.wpa_variant`
says which form worked; on hardware the first one did.

**A wrong password.** The access point cannot check message 2's MIC, so it
sends message 1 again and gives up after a few tries (reason 15, 4-way
handshake timeout). Two message 1s, or that reason, with no message 3 in 8 s,
stop the join with `WIFI_CONN_BADPASS`; Settings says "Wrong password?". From core
168 that has to happen on two tries, since a weak signal can look the same.

**The SNonce** comes from a seed the ARM9 hashes from its timer around the
PBKDF2 work, mixed with the core's timer when the handshake starts: unique per
join, though not from a hardware random source.

## Staying joined: the terminal's network

With `WIFI_OPT_STAY` (`0x100`) a join that got an address and the router's
MAC does not leave at the end: the core keeps the link as a session
(`WifiShared.session` = 1) and returns, free for audio and the GPU again. The
firmware keeps the association by itself. Until core 168 nothing read the chip
before the next command, so frames queued up in it meanwhile; now the core looks
once a second. A new boot of any kind ends
the session (the chip is reset), and so does anything that means only a reset
can bring the network back (see *When a session stops working*).

`AUDIO_CMD_WIFI_NET` (12) runs one operation on the session, `arg0` one of
`WIFI_NETOP_*`, with its operands and results in `WifiNetIo` at `0x233B8100`
(`include/wifi.h`). Each first reads what queued up since the last command
(64 frames at most), then checks that the session can still carry anything;
if it cannot, the session ends and the answer is `WIFI_NETS_NOLINK`.

| Op | Does |
|----|------|
| `STATUS` | only that: whether the session is still good |
| `DNS` | an A query for `name`: since core 160 to the server that last answered, then the one DHCP gave (the router if none), then 1.1.1.1 and 8.8.8.8, one try each (two for the last good one and, from core 168, for the network's own), at most 2 s a try; a server that answers with a failure (SERVFAIL, REFUSED) is passed over. `ip`, or `NONAME` (NXDOMAIN), `DNSFAIL`, `BADNAME`, `TIMEOUT` (before core 160: the DHCP server alone, up to three tries) |
| `PING` | one echo to `ip` with `seq`: 56 data bytes as Linux sends; `rtt_us`, `ttl`, `bytes`, `from`, or `ICMPERR` with the type and code of an unreachable or time-exceeded that quotes our echo |
| `LEAVE` | `WMI_DISCONNECT`, and the session ends |
| `HTTP` | one HTTP exchange over TCP with `ip`:`port` (core 114): the request at `WIFI_HTTP_REQ` (`0x233B9000`, 2 KB) goes out, the reply comes back at `WIFI_HTTP_RESP` (`0x23200000`, 960 KB from core 127, 1020 KB in cores 115-126, 8 KB at `0x233B9800` before core 115) until the server closes or its `Content-Length` is in; `resp_len`, `stage`, `resent`, or `REFUSED` (RST), `TOOBIG`, `TIMEOUT` |
| `TCP` | a connection with `ip`:`port` that the ARM9 drives through `WifiTcp` until it closes it (core 121; see *A connection the ARM9 drives*); `stage`, `resent`, or `REFUSED`, `NOHOST`, `TIMEOUT` |
| `TCP_BG` | the same, but the command ends as soon as the SYN is out, and the core keeps the connection going between other commands (core 124; see *A connection in the background*) |
| `UDP_BIND` | from core 126: datagrams to and from local port `port` (0: the core picks one from 49152) go through `WifiUdp`, in the background, until `UDP_UNBIND`, a join, a probe, `LEAVE`, the session ending, or 15 s without an `alive` bump; binding again moves it and empties the rings. `TOOBIG` for port 68, the DHCP client's (see *A UDP port for apps*) |
| `UDP_UNBIND` | from core 126: the port closes |
| `TCP_BG2` | from core 127: a second background connection, the same as `TCP_BG` but through its own `WifiTcp` at `0x232F0000` (see *A second connection, and listening*) |

From core 127 an `ip` of 0 in a `TCP_BG` or `TCP_BG2` request listens on
`port` instead of connecting.

A frame for an address off our subnet goes to the router's MAC; one on the
subnet first needs that host's MAC, asked for with ARP (one entry is kept).
Each wait is `timeout_ms` (100 to 10000, 2000 by default; for `HTTP` it
bounds the whole exchange, up to 20000; for `TCP` the connect and each wait
for an acknowledgement, up to 20000). The TCP details are in
docs/account.md, *The network underneath*.

### A connection the ARM9 drives

`WIFI_NETOP_TCP` (core 121, `wifi_op_tcp` in `WiFi11.c`) is for TLS, which
needs a connection that lasts across several round trips while the ARM9
computes between them. The command opens the connection and does not end
until the connection does, so for its whole life the core services the chip
(every 2 ms, or at once when a segment comes) while the ARM9 works. They talk
through `WifiTcp` at `0x233F0000` (`include/wifi.h`):

| Part | Size | Written by |
|------|------|------------|
| `tx_head`, `rx_tail`, `close`, `alive` | one 32-byte line | the ARM9 |
| `state`, `tx_tail`, `rx_head`, `eof`, `end_status` | one 32-byte line | the core (the ARM9 sets them once, before posting) |
| `tx` | 16 KB ring | the ARM9 |
| `rx` | 32 KB ring | the core |

`end_status` (core 126, in what was padding) is the `WIFI_NETS_*` the connection
ended with, written with `WIFI_TCP_CLOSED`; `WifiNetIo.status` still gets it too,
for older ARM9 code, but from core 126 a `DNS` op may run beside the connection and
write `WifiNetIo` meanwhile. On an older core `end_status` stays 0, so the ARM9
reads it only from core 126 (`appnet_tcp_status`).

Counters are byte totals since the connection began; a ring position is the
total modulo the ring's size. Each side writes only its own line, since a
cache line both wrote would be written back over the other's value. The ARM9
caches FCRAM and the core does not, so the ARM9 side (`src/os/WiFiTcp.c`,
linked by the OS and both app runtimes) cleans what it wrote, the data before
the counter, and invalidates before it reads.

- **Sending**: bytes between `tx_tail` and `tx_head` go out as the server's
  window allows, in segments of up to 512 bytes, and stay in the ring until
  acknowledged; `tx_tail` follows the acknowledgements. Nothing acknowledged
  for the retransmission timeout (1 s, doubling to 4 s) sends everything
  again from the first unacknowledged byte.
- **Receiving**: in-order data goes into `rx` (from core 168, data that arrived
  early too, in its place, counted once the gap before it is filled). `NetState`'s receive buffer is
  a ring now, with `tcp_rx_done` the ARM9's `rx_tail`; the one-shot `HTTP`
  op leaves that 0 and reads its buffer as before. The window announced is
  the ring's free room, at most 8 KB; once the ARM9 has freed a segment's
  worth (1200 bytes) more than the last window said, a window update goes
  out.
- **Ending**: `close` = `WIFI_TCP_FIN` sends a FIN after the last byte (again
  after a retransmission that went back past it), then waits for its
  acknowledgement and up to 0.5 s for the server's FIN, 3 s at most from
  when it was asked for, whether or not the FIN could be sent; `WIFI_TCP_ABORT`
  sends a RST at once. The server's FIN sets `eof`; its RST ends the command
  with `REFUSED`. Nothing acknowledged for `timeout_ms` ends it with
  `TIMEOUT`, and so does an ARM9 that has not bumped `alive` for
  `WIFI_TCP_ALIVE_MS` (15 s), so a crashed or forgetful caller cannot hold
  the core.

While it runs the core takes no other command, as with every Wi-Fi command:
the OS draws straight into the framebuffers (`wifi_direct_on`), and nothing
may post presents or sounds. When nothing moved, the ARM9 side waits on the
timer rather than polling FCRAM, which the core runs its code from.

Checked on a PC (2026-10-28): the real `wifi_op_tcp`, `Net11.c` and
`WiFiTcp.c` against a model server over a simulated link, 11 cases (clean; 5%
loss with reordering and a 40 KB request that wraps `tx`; ARM9 stalls that
fill `rx` to a zero window; 10% failed sends; the microsecond clock wrapping
mid-way; a server RST; an ARM9 abort; the `alive` watchdog; a server that
never answers), every byte checked. A clean link with a 40 ms round trip
moves about 180 KB/s, what the 8 KB window allows. Reordered segments are
dropped and sent again (in-order data only, as before), which slows a link
that reorders a lot; from core 168 they are kept.

### A connection in the background

`WIFI_NETOP_TCP_BG` (core 124) is `WIFI_NETOP_TCP` for something that has to keep
drawing and playing while bytes arrive, which a video does. `wifi_op_tcp` was cut
into `tcp_begin`, `tcp_step` and `tcp_end`; the old operation loops over them
inside its command, while this one acks once the SYN is out and `wifi11_tick()`
takes one step on every pass of the core's main loop, reading only frames that
have already arrived. So presents, sounds, the touchscreen, the lid and the system
menu all work during the connection. `WifiTcp.state` reaching `WIFI_TCP_CLOSED`
is its end, and `WifiNetIo.status` says how, as before.

Only one TCP connection runs at a time. Until it ends, `STATUS` acks without
touching `WifiNetIo`, which still reports on the connection. From core 126 `DNS`,
`UDP_BIND` and `UDP_UNBIND` run beside it: a lookup pumps the chip as any op does,
so the connection's segments are taken (and acknowledged) meanwhile, though
`tcp_step` does not run until the lookup is over (up to three tries of
`timeout_ms`). The connection keeps the status it will end with in `TcpRun`, so the
lookup cannot change it. Anything else, such as the OS needing the network after an
app crashed, ends the connection first, so nothing waits out the 15 s `alive`
limit; before core 126 a `DNS` did too. A boot or a probe does the same.

### A UDP port for apps

`WIFI_NETOP_UDP_BIND` (core 126) gives the ARM9 one UDP port, for the C SDK's
datagram sockets. Like a `TCP_BG` connection it lives between commands:
`wifi11_tick()` serves it on every pass of the core's main loop, beside a TCP
connection or alone, and the frames it reads are only those already in the chip.
`WifiUdp` at `0x233FC100`, after `WifiTcp`, holds it (`include/wifi.h`):

| Part | Size | Written by |
|------|------|------------|
| `tx_head`, `rx_tail`, `alive` | one 32-byte line | the ARM9 |
| `state`, `port`, `tx_tail`, `rx_head`, `dropped`, `unsent` | one 32-byte line | the core |
| `tx` | 4 KB ring | the ARM9 |
| `rx` | 8 KB ring | the core |

It ends at `0x233FF140`, in what was free below the PCM buffer at `0x23400000`
(`_Static_assert`s in `WiFi11.c` check both ends). A datagram is a record: an
8-byte head (the address, the port and the length, big-endian as on the wire) and
the bytes, padded to 4; records wrap around the end of a ring byte by byte, and
counters are byte totals as in `WifiTcp`. The ARM9 side is `src/os/WiFiUdp.c`
(`wifi_udp_*`), which apps link.

- **Receiving**: `net_rx` (`Net11.c`) takes a datagram for the bound port sent to
  our address, to 255.255.255.255 or to our subnet's broadcast address; a
  checksum, when the sender gave one, must sum right, and fragments are dropped
  (nothing puts them back together). `udp_deliver` copies it into `rx` with the
  sender's address and port, or counts it in `dropped` when there is no room.
  One frame can carry 1472 bytes (`WIFI_UDP_RECV_MAX`).
- **Sending**: up to four records a pass. A datagram to a host off our subnet goes
  to the router's MAC, a broadcast to `ff:ff:ff:ff:ff:ff`; one to a host on our
  subnet whose MAC is not known sends one ARP request and waits for the answer,
  without holding up the core, for up to 1 s, then is dropped and counted in
  `unsent`. A frame the chip has no credit for is tried again on the next pass, 64
  times at most. A datagram carries at most 524 bytes (`WIFI_UDP_SEND_MAX`, one
  frame of `NET_TX_MAX` as TCP sends them).
- **Ending**: `UDP_UNBIND`, a join, a probe, `LEAVE`, the session ending, or 15 s
  with no `alive` bump (`WIFI_TCP_ALIVE_MS`) sets `state` to `WIFI_UDP_OFF`. A
  lookup never answers to the bound port: `wifi_op_dns` picks another for itself.

Checked on a PC (2026-11-07, `sdk/tests/host`): `net_udp` and `net_rx` as they
are, building datagrams in one `NetState` and taking them apart in another (31
checks: the frame, the checksum, ports, our address, both broadcasts, damaged
lengths and checksums, fragments). The rest of the core's side (`udp_bind`,
`udp_step`, `udp_mac`, the tick, `DNS` beside a connection) was built and read, and
the ARM9 side was run against a model of it; none of it has run on a console.

On top of it, `appnet_stream_*` (`src/os/AppNet.c`) runs HTTP/1.1 keep-alive GETs
over one connection, and `tls_stream_*` (`src/os/Tls.c`) runs TLS over it without
waiting anywhere, so an app pumps them between its other work. A plain `https://`
request is still one connection per request (`tls_exchange`), which costs a full
handshake each time; a stream only pays for one. `curl --speed URL` in the
Terminal measures a stream and keeps drawing as it goes.

A stream's redirects resolve as `appnet_http`'s do, from the root, beside the path,
as a query alone or to another host, with the same rule for the caller's keys: the
`Authorization` and `Cookie` lines go only to the first URL's host, port and scheme.
A reply with no Content-Length is read until the connection closes, and a connection
the server closed while idle is replaced rather than failing the next request.
Chunked replies are refused with a message, since nothing here undoes them, and a
reply over 4 GB likewise.

The TCP window is still the 8 KB of `NET_TCP_WND`. On a New 3DS at full power (the
maintainer's console, 2026-11-02) `curl --speed` read a 10 MB file at about 300 KB/s
with the Terminal drawing throughout, against 160 KB/s before core 124.

### A second connection, and listening

Core 127 (PR 45 by Cracko298, 2026-11-12, `AUDIO_TCP_LISTEN_VERSION`) adds two
things to the background connection:

* **A second channel.** `WIFI_NETOP_TCP_BG2` runs another connection beside
  the first, with its own rings at `WIFI_TCP2_ADDR` (`0x232F0000`, 49,216
  bytes, between the HTTP reply buffer and `AudioCtrl`; a static assert in
  `WiFi11.c` keeps it there). On the core it is `g_net_extra` and `g_tr[1]`;
  `wifi_data_rx` offers it any IPv4 TCP frame the first channel turns down.
  To make room, the HTTP reply buffer shrank to 960 KB (`0xF0000`).
* **Listening.** With `ip` 0 the core waits on `port` (`NET_TCP_LISTEN`),
  answers a SYN with a SYN-ACK (resent on the retransmission timer, the
  peer's MAC taken from the SYN's frame) and opens the connection on the
  ACK. One connection per listen, no backlog; a listener needs `alive` bumps
  like any connection. `WifiTcp`'s last words became `peer_ip`, `peer_port`
  and `local_port`.

A `TCP_BG` on a channel that is still running now answers `WIFI_NETS_BUSY`;
before, it replaced the connection. On the ARM9, `wifi_tcp_select(channel)`
(`WiFiTcp.c`) points every `wifi_tcp_*` call at one channel's rings, and
AppNet has `appnet_tcp_open_channel()`, `appnet_tcp_listen_channel()`,
`appnet_tcp_release_channel()` and `appnet_tcp_listen()` (channel 0).
`wifi_tcp_select()` sets a global, and streams, sockets and TLS use channel 0
without selecting it, so since 2026-11-26 `appnet_tcp_open_channel()` puts
channel 0 back before it returns (PR 45 left channel 1 selected); code that
uses channel 1 selects it around its own `wifi_tcp_*` calls. The C SDK's `listen()` and `accept()` use channel 0
(see `sdk/README.md`, *Sockets*). None of this is recorded as tried on a
console.

### Wi-Fi runs uncached

Beta 8, the first release with the core's caches (every model) and full power
(804 MHz and the L2, New models), was reported as joining and getting an address
while much of what followed failed, more on New models. Beta 7 ran the core at
268 MHz with neither. The suspected cause is timing: the driver's gaps between
SDIO commands had only ever come from how slowly uncached code runs. Which
access needs the time is not known.

From core 155 `wifi_pace()` (`Core11.c`) turns the caches and the L2 off for a
probe, a boot or a network operation, and keeps them off while a `TCP_BG`
connection or the UDP port is up. The clock is left alone. They stay on while
other cores run jobs, since the L2 is theirs too. This was built, not yet tried
on a console. Expect the download rate of before core 124 (about 160 KB/s).

### When the network's own DNS server does not answer

Reported on a New 3DS (2026-12-08, Beta 8 and Beta 9 alike): Wi-Fi joins,
`ping 1.1.1.1` works, but `ping example.com` says "Temporary failure in name
resolution", Aurora accounts time out and aShop cannot be reached. Every one
of those starts with a name look-up, and only the server DHCP named was ever
asked, so a router with its DNS relay off (or a filter that drops the
console's queries) left the console with addresses and no names. The Account
API was answering all along (`/v1/health`). From core 160 `wifi_op_dns` falls
back to 1.1.1.1 and 8.8.8.8 and keeps asking whichever answered first, until
the next join, and the terminal's `ping` says which servers it asked when a
look-up fails. Not yet confirmed on that console.

### When a session stops working

Until core 168 nothing read the chip between commands, and much of what can go
wrong with it shows only in what it stops doing. Until core 123 a session that could no
longer work kept `WifiShared.session` at 1, so the OS went on using it and
never joined again: every request failed until Settings > Wi-Fi or a reboot
reset the chip. The maintainer saw that on hardware (2026-11-01): after some
`curl`, aShop or account requests, the network stopped working until then.

Since core 123 the core ends the session itself, and says why:

| `session_end` | When |
|---------------|------|
| `WIFI_END_LINK` | a `DISCONNECT` that was not ours; `session_reason` holds the firmware's reason |
| `WIFI_END_ASSERT` | the firmware's debug counter was set, in a pass of the registers that read clean (a failed read of that bit used to count, and nothing clears it but a boot) |
| `WIFI_END_CHIP` | the CCCR registers fail on the current clock and again on 523 kHz (failing only on the fast clock is a step down, not an end) |
| `WIFI_END_CREDITS` | no send credit at the start of an operation, and none after 2 s of reading. A credit report comes in the trailer of a frame, so a frame dropped because it read wrong takes its credits with it, and nothing else gives them back |
| `WIFI_END_SEND` | 8 frame writes in a row failed |
| `WIFI_END_RECV` | 8 frames in a row could not be read as their lookahead announced |
| `WIFI_END_LEASE` | from core 168: the DHCP lease ran out unrenewed, or the server refused to renew it |
| `WIFI_END_LEFT` | `WIFI_NETOP_LEAVE` |

`http_online()` (account, aShop) and the terminal's `net_join()` (`ping`,
`curl`) now send `STATUS` every time instead of trusting what the OS last
heard, as `appnet_join()` always did, so the next request after a session ended joins again by
itself: about as long as joining in Settings takes, and nothing else to do.
`wifi_direct_off()` is where `wifi_online()` takes the core's word, which also
covers the terminal's `curl`, whose commands AppNet.c posts itself; it used to
stay "online" after the session had gone, so `curl` could not recover at all.

`session_ends`, `session_end` and `session_reason` outlive the join, so
`systemctl status wifi` can say what happened (docs/terminal.md).

Also in core 123, for what can start such a failure:

- **A port for each connection.** `wifi_now()` restarts with every command, so
  the source port and first sequence number taken from it came out nearly the
  same each time. A server can hold a closed connection for a minute, and a SYN
  on that port with a lower sequence number only draws an ACK of the old
  connection, so about every other new connection could hang until it timed
  out. Ports now run on in turn from where the join's length left them.
- **The I/O abort.** After a CMD53 fails in a network operation, the CCCR's
  I/O abort (`0x06`, SDIO spec) ends whatever the chip thinks is still going on;
  resetting the controller alone leaves that side as it was.
- **A failed write steps the clock down**, as a failed read did; it used to
  come back on the same clock next time.
- **A key that could not be sent stays ready.** With no credit at that moment,
  a new group key was forgotten, and without it no ARP request is understood,
  so the router soon cannot reach the console.
- A frame whose header does not match its lookahead is dropped on the slow
  clock too.
- The join starts the bus ladder and CMD53 reads over: the chip is new.

Checked on a PC (2026-11-01): the real `WiFi11.c`, its controller and timer
calls replaced by a simulated AR6014 and server, and the real `Net11.c`, 22
scenarios on the old source and the new. The old one gets stuck in the cases
above (with a server holding the last connection, 2 connections of 6 worked,
and all 20 connections used one port); the new one passes all of them. Which
of these the console hit is not known: `systemctl status wifi` says, from now
on, when one happens.

### Staying connected, from core 168

By Cracky (2026-12-26), written on core 166. Checked here on a PC only: the host
tests, and a new one in `test_net11.c` that sends a reply over a link losing up to
30% of its segments and repeating, overlapping and reordering the rest.

**Between commands** (`wifi11_idle()`, from the core's main loop). Once a second,
for about 3 ms, the core reads what the chip has queued and answers it (ARP, a group
rekey). It does this only on the fast clock with CMD53 reads working, right after a
command or after 50 ms without one, and never while other cores run jobs. Three bad
passes in a row stop it until the next network operation.

**The lease.** Half way through it the core sends a renewing REQUEST, and again every
30 s until it is answered. A lease that runs out, or a NAK, ends the session with
`WIFI_END_LEASE`, and the next request joins again.

**The router dropping us.** After `WIFI_END_LINK` the core keeps the address and the
PMK, and the next `STATUS`, `DNS`, `PING` or `HTTP` first associates again with the same
access point (`wifi_relink()`: 4 s to associate, 4 s for the keys, then ARP). If that
fails, the ARM9 joins from the start as before.

**TCP** (`Net11.c`). Up to four runs of data ahead of a gap are kept
(`NET_TCP_AHEAD`), a FIN among them. Three duplicate ACKs resend the first
unacknowledged segment at once, and a window that stays shut is probed after 1, 2
and then every 4 s.

**Coming up and joining.**

- The waits around reset and the firmware start now last a set number of
  milliseconds as well as their old loop counts, which passed faster at 804 MHz.
- The chip gets up to 100 polls to say it is ready instead of 4, and a start that does
  not reach `WMI_READY` is redone once from a cold start if 75 s have not passed.
- A chip that refuses channels 12 and 13, or hears nothing at all with them, is asked
  again for 1-11 (`WifiShared.scan_chans`, `chan_why`).
- A scan may take 30 s, a second look for a network asks for it by name, and a full
  list keeps the strongest 16.
- DHCP and ARP frames the chip has no credit for are tried again instead of lost.
- A key already installed is not installed again when message 3 is repeated, since
  that would start its packet numbers over.
- The bus climbs a step back up after 256 good frames, then 512, and so on.

**On the ARM9**, a command waits for the last one to be acknowledged (`post()`, 3 s at
most) and counts as done only then. The status bar's icon follows the core's own word.
The account and aShop, downloads, and C SDK sockets join again and try once more when
the link was gone as they started.

### The bus in network operations

Since core 115, `wifi_net_op` switches the bus up for its operation
(`wifi_bus_up` in `WiFi11.c`) and leaves it there until the next boot, whose
`wifi_ctrl_init` starts again at 523 kHz:

- **Frames by CMD53.** `wifi_htc_recv` reads a frame one HTC block (128
  bytes) per CMD53 in byte mode, at the mailbox addresses the CMD52 reads
  used, instead of one CMD52 per byte. As ath6kl does, the first four bytes
  must equal the lookahead the frame was announced with.
- **A faster clock.** The divider goes to the first of 16.8, 8.4, 4.2 and
  2.1 MHz (`bus_divs`) at which four CCCR registers (revision, bus interface,
  card capability, function 1's block size) read as they do at 523 kHz, 10 ms
  after each switch as Linux's tmio driver waits.
- **Stepping down.** A failed command or a header that does not match on the
  fast clock drops the frame and moves one step down the ladder, for the
  rest of the session (`g_bus_step`); a failed CMD53 has already reset
  the controller to 523 kHz, and the rest of its frame is drained by CMD52. A
  CMD53 read failing at 523 kHz goes back to CMD52 reads for the session
  (`g_rx53_bad`). A command that timed out never reached the chip, so its
  block is still in the mailbox; any other failure took the block.
- Only on a 1-bit bus (write styles 0 and 1), the width a failed CMD53
  resets the controller to.
- **Frames over 512 bytes (core 156, PR 59).** A byte-mode CMD53 carries
  its length in 9 bits (0 meaning 512), so until core 156 `wifi_htc_send`
  sent any frame padded past 512 bytes cut short: a TCP segment of more than
  442 bytes, and every retransmit of it, so the connection stalled (#58). It
  now writes a longer frame in pieces of at most 512 bytes, the addresses
  still ending at the mailbox's end, where the target takes the last byte as
  the frame's end; `wifi_cmd53` refuses a byte-mode transfer over 512 bytes
  instead of sending it short. Tested by the contributor on an Old 3DS: an
  844 KB SFTP download arrived intact at 29.6 KB/s.
- The poll while waiting for a frame is 1 ms instead of 10.

`WifiShared` publishes the divider, whether CMD53 reads are on and the
failed commands (`bus_div`, `bus_rx53`, `bus_errs`); the terminal's
`systemctl status wifi` shows the clock, and "byte reads" when CMD53 reads
were given up.

The TCP window stays at 8 KB (`NET_TCP_WND`) whatever the buffer holds:
about what the chip was seen to keep while frames took 0.3 s each. A larger
window is the next thing to try once the faster reads are proven, since a
segment the chip drops used to cost everything sent behind it (in-order data only,
until core 168).

On the ARM9, `src/os/WiFi9.c` posts the command and waits for it with the
screens drawn directly (`wifi_net()`), and `wifi_net_join()` in `os_main.c`
joins the network saved in Settings > Wi-Fi with `CONNECT | STAY`. The
terminal's `ping` (docs/terminal.md)
joins first when there is no session, shows the seconds while it does, then
resolves the name and sends one echo a second. The status bar's Wi-Fi icon is
white while a session is up (`wifi_online()`).

### Apps on the network

Auric and C apps use the network too (2026-10-08; checked on a PC against a
simulated core, then Auric's `examples/net.aur` worked on a New 3DS; the C
SDK's `net` example has not been tried on a console). An app has replaced the OS in
memory, so `src/os/AppNet.c` (with `include/appnet.h`), which both the C SDK
and the Auric runtime link, posts the core's commands itself as `WiFi9.c`
does for the OS:

- **Joining** (`appnet_join`): a `STATUS` first, since a session the OS or
  another app left is still up; otherwise `SD:/Aurora/wifi/network.txt`,
  the firmware staged at `WIFI_FW_ADDR` and `WifiReq` written, and a boot
  with `CONNECT | STAY`, as `wifi_net_join()` does. The firmware staging
  (`wifi_fw_stage`), the request (`wifi_request`, `wifi_request_clear`)
  and the reason a join failed (`wifi_join_why`) are in
  `src/os/WiFiJoin.c`, shared with the OS.
- **DNS, ping, one TCP exchange** are `WIFI_NETOP_DNS`, `PING` and `HTTP`;
  names are kept (eight) and looked up again when a server did not connect
  (not when the call never reached the network because the core was taken).
- **Sockets** (C SDK 1.6, `sdk/runtime/app_socket.c`): a TCP socket is a
  `TCP_BG` connection (`appnet_tcp_open`), a UDP socket the core's UDP port
  (`appnet_udp_bind`, core 126). While a socket holds the TCP connection,
  AppNet refuses every other call rather than let the core end it: all but a
  link check before core 126, all but lookups and the UDP port from 126.
  `net_connected()` and the join answer from the connection itself then, since
  the core leaves `WifiNetIo` alone for a `STATUS` meanwhile.
  `https://` goes over `WIFI_NETOP_TCP` with TLS on the ARM9 (`Tls.c`,
  `docs/tls.md`), from core 121.
- **HTTP** is built on the ARM9: HTTP/1.0 with `Host`, `Connection: close`
  and `Accept-Encoding: identity`, the path percent-encoded, a
  `Content-Length` for a body; the whole request within `WIFI_HTTP_REQ_MAX`
  (2 KB). The reply is parsed in place at `WIFI_HTTP_RESP`: chunked bodies
  undone, `Content-Length` and `Content-Range` read, and 301/302/303/307/308
  followed up to five times (303, and 301/302 after a POST, become a GET).
  `https://` URLs and redirects to them go over TLS (core 121 and later; on
  an older core they are refused with the reason).
- **Downloads** (`appnet_download`) ask for Range pieces sized as aShop's
  are (64 KB first, then 16 to 512 KB for about 3 s each, halved after a
  failure that may pass), write them to `<path>.part` and rename it; a
  server that ignores Range sends the whole file, which then must fit in
  960 KB (1020 KB before core 127).
- Between posting and the acknowledgement the core does nothing else, so
  the runtimes post nothing else: the SDK copies frames to framebuffer A by
  the CPU for a `net_on_wait()` handler and drops sounds, and HOME pressed
  meanwhile leaves once the call is over. A call needs core 115 or later
  (`APPNET_CORE_VERSION`), where replies are at `0x23200000`.

The APIs are in `sdk/README.md` (*The network*) and
`auric-lang/docs/language.md` (*The network*).

## Settings > Wi-Fi

The console-side setup. The Settings row shows the saved network's name.

- **Search for networks** boots the chip and scans (about 20 s). The list has
  one row per name, strongest first, with signal bars and a lock on secured
  networks; hidden networks are left out. Saved networks stay listed even when
  the search did not see them; the active one is tagged "Active", the others
  "Saved".
- **Picking an open network** saves it and joins it (about half a minute),
  and the console stays joined for the terminal. The top screen then says
  `Connected to ...` with the address, the router and the pings, or why it stopped: not found (the 3DS only sees 2.4 GHz, channels 1
  to 13), the firmware's disconnect reason, no DHCP answer, and so on.
- **Picking a saved network** (Beta 8) joins it at once with its saved
  password, and makes it the active one.
- **Picking a secured network** that is not saved opens the keyboard in its
  password mode (**X** opens it for a saved one too, to change its password),
  filled in with the saved password if there is one: the `abc`
  key (or L) cycles lower case, upper case and a layer with every ASCII
  symbol; B deletes, START is done, SELECT cancels. A password of 8 to 63
  characters (or a 64-hex-digit PSK) is saved with the network and the
  console joins it. A wrong one ends with "Wrong password?".
- Networks AuroraOS cannot join show their security as a tag (`WPA3`,
  `802.1X`, `WEP`, `WPA`, `TKIP`) and say why when picked.
- **Y** on a saved network forgets it; if it was the active one, the next
  saved network becomes active.
- Without the firmware on the SD card it first offers to copy it from the
  console (see the next section).

The active network is kept in `SD:/Aurora/wifi/network.txt`, two lines,
`ssid=` and `password=`, in plain text; apps and the terminal join with it.
Since Beta 8 (PR 51) up to eight networks are remembered in
`SD:/Aurora/wifi/networks.txt` (`WIFI_NETS_FILE`), the same two lines per
network, most recently used first. A network in `network.txt` that the list
lacks is added to it when Settings > Wi-Fi loads, so an older card keeps its
network. When a ninth is saved the oldest is dropped. While a command runs the core cannot
present frames, so the progress screen (what the chip is doing, a spinner,
the seconds) is drawn straight into the framebuffer on screen, with CPU
drawing only. B twice stops waiting; the screen then stays on a "still
finishing" page until the core is done, and B there leaves Wi-Fi settings.

## Copying the firmware on the console

When Settings > Wi-Fi opens (also from the setup wizard's Network step, whose
*Set up Wi-Fi* opens the same screen) and `SD:/Aurora/wifi` lacks any of the
five files the driver loads, it says so and asks **"Wi-Fi firmware required: Copy it from
this console?"**. Yes moves to a warning, **"This action accesses the system
NAND. Proceed?"**, with a code of five buttons drawn at random from Up, Down,
Left, Right, A and B (never the same twice in a row). The code has to be
pressed in order; a wrong button turns the chips red and starts it over, and
SELECT, START or the Cancel button leave without touching the NAND. Then the
copy runs, about a second, with its five steps on the top screen, and ends on
"Wi-Fi firmware saved" or on the step that failed and why. The files are the
six `tools/nwm_extract.py` writes, byte for byte the same.

What it does (`src/os/FwDump.c`, `src/os/Nand.c`, `src/os/Aes.c`):

1. **Read the system NAND.** The eMMC is brought up for reading with
   GodMode9's `Nand_Init()` sequence (`sdmmc_nand_init`), and sector 0, the
   unencrypted NCSD header, gives CTRNAND: the partition with file system type
   1 and crypt type 2 (Old 3DS) or 3 (New 3DS). CTRNAND is AES-CTR encrypted
   with keyslot 0x04 or 0x05. The bootrom leaves both keyXs and the 0x04 keyY;
   the New 3DS's 0x05 keyY is the value its firmware sets (Luma3DS's
   `crypto.c` sets the same value; it matches GodMode9's SHA-256 check for
   it). The counter is the first 16 bytes of SHA-256 of the eMMC's CID plus
   the byte offset divided by 16. Before anything else reads it, CTRNAND's
   first sector must decrypt to an MBR, so a wrong key stops here. CTRNAND is
   then FatFs drive `1:`, through a hook in `src/diskio.c`.
2. **Find the Wi-Fi module.** The newest `*.app` in
   `1:/title/00040130/00002d02/content` (then `20002d02`) whose NCCH program
   ID is NWM's.
3. **Decrypt the module.** The exheader and the ExeFS are decrypted with
   keyslot 0x2C (keyX from the bootrom, keyY the first 16 bytes of the NCCH
   signature) and the NCCH counter (version 0 and 2: the partition ID
   big-endian and the section type; version 1: the partition ID and the
   section's offset). Only this original NCCH crypto is handled: a module with
   a fixed key, a seed or a 7.x-and-later keyslot is reported, since those
   keys are not on the ARM9.
4. **Extract the firmware.** The ExeFS `.code` is unpacked (the 3DS's
   backwards LZ, when exheader flag bit 0 says so) and the blobs are found the
   way `tools/nwm_extract.py` finds them: the literal pool marked
   `0x00524C00`, `0x000003ED`.
5. **Save it to the SD card.** Six files in `SD:/Aurora/wifi`; if one cannot
   be written, all six are removed again.

**Nothing writes the NAND.** The SD/MMC driver has no eMMC write at all, and
FatFs drive 1 refuses writes (`RES_WRPRT`) and reports itself write-protected.
The NCCH keyslot's keyY is changed, as any NCCH load does.

The copy uses the image viewer's buffers (`0x25100000` for the `.code`,
`0x25700000` for it unpacked), idle while Settings is open.

Checked on the PC: SHA-256 against the standard vectors; `Nand.c` against
fake NANDs for both crypt types, encrypted with a stand-in for the AES engine
(partition table, keyslot, counter offsets, aligned and unaligned reads, a
damaged MBR, no NCSD); and the whole flow in the host harness with the NWM
module this console's GodMode9 dump came from, unencrypted and encrypted both
ways: the six files matched the PC extractor's exactly, and a fixed-key, a
7.x and a missing module each stopped with their reason. The eMMC init and
the AES engine's register use follow GodMode9 and Luma3DS.

On hardware (New 3DS, 2026-10-04) the copy works: the console copies its own
firmware and joins networks with it.

## The Wi-Fi Test screen

Settings, Wi-Fi Test. **A** (or a tap) runs the probe, **R** boots `Main.type4`,
**L** boots `Main.type1`, **Y** cycles the boot preset, **B** leaves. A boot takes several
seconds; B also cuts the wait short.

| Line | Fields |
|------|--------|
| `core vN ph P clk C t/o T` | ARM11 core version, probe phase (4 = done), controller clock register, commands that timed out |
| `Cnn arg resp s0/s1` | the logged SDIO commands, green when answered; four rows once a boot has run |
| `tr S/N f C T @A:N x E/B` | boot step (3 HI, 4 STUB, 5 MAIN, 6 DONE) and sends completed, updated on every send; the first failed command (`0434` a CMD52, `0053` a CMD53 data write, `0405` a BMI reply that never came), its STAT0 \| STAT1 << 16 (bit `0x0040` of the top half is CMDTIMEOUT: the chip did not answer), the attempt and send count it failed at; reply words drained / the target-info byte count (12 expected) |
| `hb H sl S sc C` | the controller access in progress: step << 28 (1 waiting to send a command, 2 waiting for its response, 3 done; 4-8 the same for a data command, 6 moving data through the FIFO, 7 waiting for the transfer to end) \| register << 16 \| command word; `SYSTEM_SLEEP` and `LOCAL_SCRATCH` as read from the ROM |
| `drop n/id cc C t n/e` | frames drained before the connect and the last one's id; the card's CCCR after boot as bytes, FN1 block size low byte, bus width (0 = 1-bit, 2 = 4-bit), I/O ready, I/O enable (enumeration leaves `80000202`); write styles tried and a bit per style the controller refused |
| `s a b c d` | the four CMD53 styles (byte, block, 4-bit byte, 4-bit block): host int \| error << 8 \| lookahead valid << 16 \| MBOX_FRAME << 24 after the write, or, with bit 31 set, the controller's STAT1 STAT0 when it refused the write (`0040` in STAT1 is CMDTIMEOUT, `0002` CRC, `0008` data timeout; none of them with no DATAEND means the card held the line busy) |
| `scan S N nets NAME` | in place of `s` once WMI is up: the scan stage (setup, scanning, done, timeout), networks found and the strongest one's name, or `err` and the last rejected command |
| `join S ADDRESS n/m` | in place of `scan` after a join: how far it got (`notfound`, `secured`, `failed` with `rN` the disconnect reason, `nodhcp`, `noping`, `done`), the address DHCP gave, and pings answered of sent |
| `ATHEROS 0271:0201 fn1 RDY wc W o O` | chip ID from the CIS, function 1 ready, `CFG11_WIFICNT` after the write, boot preset |
| `FW Tn STEP rdy R s N nc C [b 2] pl P` | image type, boot step reached, ready flag, mailbox sends, credit waits that ran out (each ends the attempt), `b 2` when the boot was redone from a cold start, credit polls made (climbing = the ARM11 is alive) |
| `HTC id I cr C sz S [ep E]` | HTC_READY: message id, credits, credit size, and the endpoint once connected |
| `r R mb M` | when no HTC_READY came: the interrupt state, and the stub readback (`0x21006136` when the stub landed) or a peek of mailbox 0 |
| `WMI 1001 MAC ...` or `HTC ep E st S sg G r R` | the MAC from WMI_READY; otherwise the connect endpoint, status (255 = nothing came back), how far the handshake got (1 READY to 5 WMI) and the interrupt state |

In probe mode the lower lines show the diagnostic-window reads (`diag`) and the
BMI target version and type (`BMI ver 0x2300006F ty 0x00000002`) instead.

## Rules for changing the driver

Each of these was learned from a regression on hardware:

- The ARM11 must be built with `-mno-unaligned-access` (Makefile
  `ARM11_CFLAGS`): its alignment mode turns an unaligned access into one at the
  aligned address, silently. After touching ARM11 code, the core can be checked
  with `objdump -d build/audio11.elf` for `ldrh`/`strh` at odd offsets or
  `ldr`/`str` at offsets that are not a multiple of 4.
- While the core runs a Wi-Fi command it cannot present frames. The Wi-Fi Test
  and Settings > Wi-Fi draw straight into framebuffer A until the command
  finishes, and never post a command while another is still running. Drawing
  then has to be CPU only: `ui_wallpaper` copies with the GPU, so a progress
  screen uses `ui_wallpaper_rect`.
- The Wi-Fi password stays on the ARM9; the PMK made from it stays in
  `WifiReq` (wiped after the command) and in the core's handshake state
  (wiped when the join ends). Neither may be copied into `WifiShared`, which
  the screens read.
- The BMI upload is proven with byte-mode CMD53 exactly as v88 sent it. New
  transfer behaviour goes behind the `blksz` parameter of `wifi_cmd53()`, never
  into the shared path.
- The credit counter is read one byte at a time, one read per poll: every
  access to `0x450` (or its neighbours) takes a credit.
- Never send without a credit, and never read a reply the lookahead has not
  announced; abort the attempt and redo it instead.
- Every wait must end quickly when the chip goes silent. The ARM11 also polls
  touch and serves audio, so a long spin freezes the whole console.

## Historical: the BMI wall

The notes below are the state of the BMI channel as first written. BMI has
worked since core v39, when the mailbox moved to CMD52, and the firmware first
answered with HTC_READY on core v84. They are kept because the reasoning is what
found the mailbox and credit mechanism.

`BMI_GET_TARGET_INFO` (command id 8) is implemented as a first test of the BMI
messaging channel. It requires no firmware, so a valid response would prove the
channel. No response is produced. Confirmed working versus not working:

- CMD53 data phase works. Writing the 4-byte command to the mailbox completes cleanly
  (STAT0 DATAEND set, no errors, no timeouts). The transfer must use the 16-bit FIFO
  path (`SD_FIFO 0x30`, STAT1 RXRDY/TXRQ), not the 32-bit FIFO. The controller signals
  via STAT1 for these small transfers.
- The target never responds. `HOST_INT_STATUS` (`0x400`) stays at `0x10` (bit 4, the
  counter interrupt) regardless of what is written. The mailbox-data-pending bits (low
  nibble) never set, and RX_LOOKAHEAD_VALID stays 0.

Approaches tried against ath6kl's model, none of which produced a response:

- Mailbox write-address end-adjustment (`0x1000 - len`, so the packet ends at the
  mailbox boundary `0xFFF`, which is the AR600x "packet complete" trigger).
- BMI command credit. ath6kl reads a credit counter before each BMI write. The COUNT
  block (`0x420..0x43F`) reads `00 01 FF FF 35 FF FF FF`: counter 1 holds a clean
  `0x01` credit, but its decrement register `0x444` reads `0`, and most of the block
  reads `FF` (unmapped). ath6kl's counter and credit addresses do not line up on this
  chip.

Interpretation at the time: the SDIO transport is solid, but the exact BMI/HIF
control-register map (mailbox address, credit register, and whether the target CPU
is running BMI after this reset sequence) differs from ath6kl's AR6003 map and must
be taken from NWM's own code.

## The extracted firmware

`tools/nwm_extract.py` locates the firmware in the NWM `.code` via the ARM11 literal
pool (marker `0x00524C00`, verify `0x000003ED`, then (end,start) pairs;
`file_off = addr - 0x100000`) and extracts six blobs: `stub_data`, `stub_code`,
`database` and three Main images. The Main sizes match GBATEK:

| block      | size   | note                                   |
|------------|--------|----------------------------------------|
| Main.type1 | 0x1B1B | standard internet firmware (DSi-style) |
| Main.type4 | 0xA5EB | plus "Special AP Mode"                 |
| Main.type5 | 0x7A2E | Special MacFilter/GameID (no internet) |

These blobs are Nintendo's copyright. They are never committed or embedded:
each console copies its own, either on the console (Settings > Wi-Fi offers it
when they are missing; see *Copying the firmware on the console*) or on a PC
from a GodMode9 dump of NWM with this extractor. Either way `STUBDATA.BIN`,
`STUBCODE.BIN`, `DATABASE.BIN`, `MAINTYP1.BIN` and `MAINTYP4.BIN` end up in
`SD:/Aurora/wifi/`, and Settings > Wi-Fi and the Wi-Fi Test load them from
there into shared FCRAM before each boot. Main.type5 is copied but not used.

## Local wireless (UDS)

The 3DS's console-to-console wireless (`nwm::UDS`, Download Play) is built on
this same stack: the same AR6014 firmware, boot and WMI channel. It is **not**
an infrastructure join, though - the console's NWM module drives UDS over its
own **custom WMI command set** (command ids 0x60, 0x62, 0x63, 0x72 and more),
not the standard `WMI_CONNECT` / `WMI_ADD_CIPHER_KEY` path this driver uses for
WPA2. The host is a soft-AP beaconing Nintendo vendor tags; stations join, run
an EAPoL logon to get a node id, then exchange CCMP data frames whose EtherType
is 0x876D with an LLC/SNAP header identical to what `wifi_data_send` already
builds.

The protocol codec is written and PC-tested (`src/os/Uds.c`); the NWM module
has been reverse-engineered down to the exact cmd 0x60 payload, the join
sequence and the frame builders. The full protocol and the reverse-engineering
record are in [`docs/uds.md`](uds.md). No on-console UDS code exists yet; when
it does, the custom-WMI transport it needs will live beside the WMI code in
`src/os/WiFi11.c`.

## Path forward

1. Servicing the chip between commands: done for two TCP connections
   (`TCP_BG`, core 124, and `TCP_BG2`, core 127), a listening socket (core
   127) and one UDP port (core 126), which the C SDK's sockets use. UDP
   datagrams larger than one 566-byte frame (or fragments) are still to do. Keeping
   segments that arrive out of order, rather than dropping them, would help
   links that reorder.
2. WPA3 (SAE) would need the firmware to pass authentication frames to the
   host, which this one may not do; WPA2/WPA3 transition networks already
   work as WPA2.
3. Make the boot's delays real (`wifi_ms` runs 6-8 times long, see *Status*;
   the join already uses the timer). Network operations read frames by CMD53
   on a faster clock since core 115; the boot and the join could too once
   that is proven, and the 4-bit bus and a larger TCP window are left.

## Reverse-engineering setup

rizin 0.9.1 (`/d/rizin-win-installer-vs2019_static-64/bin/rizin.exe`) operates on the
flat `.dec.code`. Load with `-a arm -b 16` (Thumb-2); vaddr equals file offset; runtime
address equals vaddr plus `0x100000`. `aa` finds ~2371 functions; `aac` builds call
xrefs; `axt` lists xrefs to the current seek. Load flat (no `-B`).

For the UDS reverse engineering (2026-12-17) a different rizin build on this
machine crashed on `aa` over the same blob, so that work used targeted `pd`
plus a standalone Ghidra 12.1 headless decompile (a Java `GhidraScript`, since
Ghidra 12.x Jython needs PyGhidra) and a small Thumb BL/BLX call-graph scanner
for xrefs. Details in [`docs/uds.md`](uds.md).

NWM landmarks: SDIO command issuer at `0x24940` (calls the SDCMD writer `0x33822`);
TMIO register helper `0x187dc` (`ctrl==2` selects `0x1EC22000`); firmware-upload
dispatch `0x28ac0` (selects type1/4/5 by a byte at struct+0xC, computes
(start,size) from rodata literals: type1 `0x13f664`+0x1B1B, type5 `0x141180`+0x7A2E,
type4 `0x148bb0`+0xA5EB); descriptor register function `0x1ac20` (table `0x15d168`);
HIF cluster `0x33800..0x33b50`; upload `0x330ac`, execute `0x33244`.

## License and credits

The Wi-Fi driver code (the SDIO/BMI/HIF bring-up in `src/os/WiFi11.c`, plus
`src/os/Net11.c`, `src/os/net11.h`, `src/os/Wpa11.c`, `src/os/wpa11.h`,
`src/os/Crypto.c`, `include/crypto.h`, `src/os/WiFi9.c`,
`src/os/WiFiJoin.c`, `src/os/AppNet.c`, `include/appnet.h`, the
Wi-Fi parts of `src/os/os_main.c` (the Wi-Fi Test and Settings > Wi-Fi),
and `include/wifi.h`) is
licensed **GPL-2.0**, separately from the rest of AuroraOS. It derives register
facts and the BMI/HIF bring-up sequence from the **ath6kl legacy driver**
(GPL-2.0) as ported to the Nintendo 3DS by **Octoblimp**. Because GPL-2.0 is
copyleft, any binary that links this Wi-Fi code is covered by GPL-2.0.

Specific facts sourced from Octoblimp's ath6kl 3DS port: the BMI command-credit
register `COUNT_DEC + (HTC_MAILBOX_NUM_MAX + ENDPOINT1)*4 = 0x450`; mailbox 0 at
`0x800` (byte-increment, no end-address adjustment); `RX_LOOKAHEAD_VALID` at
`0x405`; the function-1 SDIO block size of 128; and the firmware target-address
map (`main_type1` -> `0x524C00`, `database` -> `0x53FE18`, host interest
`0x00500400`). Also from that port: `DATABASE.BIN` as a DataSet list and BDIFF
patch that the firmware applies once `hi_dset_list_head` points at it; NWM's
u16 WMI command and event header; the full 16-byte `BSSINFO` header; and the
discovery-scan sequence and values (power mode, probed SSID, scan parameters,
802.11g channel table, BSS filter, explicit channel list); and the connect
sequence (the SSID in probe slot 0, stock scan parameters, a one-channel
table, a connect pinned to the BSSID with `CONNECT_PROFILE_MATCH_DONE`), the
AR6014's auth and cipher enum values, and the data frames' `00 00` prefix.
`src/os/Net11.c` follows RFC 2131/2132 (DHCP), RFC 826 (ARP), RFC 1035 (DNS)
and RFC 792 (ICMP); `src/os/Wpa11.c` IEEE 802.11-2016 12.7 and 802.1X-2004;
`src/os/Crypto.c` FIPS 180-4, RFC 2104, RFC 8018, FIPS 197 and RFC 3394.

Facts sourced from the Linux 3DS port (GPL-2.0, techflashYT and Peugeot205GTI;
see *A working reference*): `CFG11_WIFICNT` (`0x10140180`) bit 0 as the Wi-Fi
subsystem power, `SDMMCCTL` bit 2 as the Wi-Fi SDIO power-off bit, `Main.type1`
as the image their container streams, the finish sequence that restores
`0x40c4` and `0x180c0` before `BMI_DONE`, the DATA32 block registers and the
SDIO-command bit of their SDHC driver, and ath6kl's HTC timing and interrupt
handling; and the AR6014's auth-mode and cipher numbers and its
`WMI_ADD_CIPHER_KEY` layout without a MAC address. That port in turn follows nocash's wifiboot, documented in GBATEK.

The firmware copy (`src/os/FwDump.c`, `src/os/Nand.c`, `src/os/Aes.c`) is not
part of the GPL-2.0 driver: it is GPL-3.0 like the rest of AuroraOS. Its eMMC
bring-up is GodMode9's `Nand_Init()`, as is the rest of `src/sdmmc.c`; the AES
engine's register sequences and the New 3DS CTRNAND keyY follow Luma3DS's
`crypto.c` (GPL-3.0); the code unpacking follows ctrtool's `lzss.c`; the NCSD,
NCCH and counter layouts are from 3dbrew.

## Sources

Octoblimp's ath6kl legacy 3DS port (GPL-2.0); reference PDF and driver-plan notes
in `exclude/`; GBATEK "3DS Files: Module NWM", "3DS GPIO Registers", "3DS I2C MCU
Register Summary", "MBOX Transfer Headers"; 3dbrew NWM_Services, FIRM,
I2C_Registers; nesdev.org thread t=18490; Linux ath6kl driver (`htc_mbox.c`,
`hif.c`, `sdio.c`); the Linux 3DS port's AR6014 support (`Peugeot205GTI/linux-3DS`
PR 3, `Peugeot205GTI/arm9linuxfw` PR 2), which follows nocash's wifiboot.
