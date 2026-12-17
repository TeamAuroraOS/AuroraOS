# Local wireless (UDS) and Download Play: design and protocol notes

## Status

**Stage 1 done on the PC (2026-12-17); no console code yet.** The pure codec
(`include/uds.h`, `src/os/Uds.c`) builds and parses beacons, SecureData frames
and EAPoL logon frames, and derives the data CCMP key and DLP checksum. Its
host test (`sdk/tests/host/test_uds.c`, 8 scenarios, 73 checks) passes,
cross-checked byte for byte against an independent Python implementation in
`run.py` (MD5/SHA-1 from hashlib, a reference AES). The codec is not yet in the
firmware Makefile or called by the driver.

**Stage 3 RE deep-dive done (2026-12-17), Ghidra-confirmed.** UDS runs over
NWM's **custom WMI command set** (cmd 0x60/0x62/0x63/0x72...), not the standard
ath6kl connect/key path. The join recipe, the exact cmd 0x60 payload and the
LLC/SNAP framing are decompiled and recorded under *RE landmarks* below. Stages
3 (join) and 4 (host) share this custom-WMI transport, so building that minimal
transport is the next coding task. No join code written yet.

This document is the design and the
reverse-engineering record for giving AuroraOS the 3DS's own local wireless,
the way Nintendo's NWM module does it, so Aurora apps can host and join local
networks and exchange packets with each other and with real 3DS consoles.
Requested by Cracko298 (`exclude/todo.txt`): "the 3ds encryption for wireless
and local Play ... full access to the wifi chip ... proper multiplayer
protocols and the ability to send and receive packets ... mainly for Local and
Download Play."

The infrastructure Wi-Fi driver (join a router, DHCP, TCP/UDP) already works;
this builds a second mode on the same SDIO/BMI/HTC/WMI foundation. See
`docs/wifi.md` for that foundation. Everything here is GPL-2.0, like the rest
of the Wi-Fi driver, because it derives register and protocol facts from the
same GPL-2.0 references.

### Decisions (maintainer, 2026-12-17)

- Play with **Aurora consoles and real 3DS** (speak Nintendo UDS on the air;
  the real-3DS side is in practice 3DS homebrew using libctru UDS with a known
  password, since retail games keep secret passwords and their own protocols).
- Download Play means **both**: Aurora-to-Aurora app sharing *and* the
  Nintendo-compatible protocol (sending a homebrew CIA to a stock console's
  Download Play). **Local play is built first; Download Play after it works on
  hardware** and a second console is available.
- Apps get **local-network packets** (send to one peer or all peers on a data
  channel, like libctru `udsSendTo`/`udsPullPacket`) and, if the firmware
  allows it, **raw 802.11 frames** (to be investigated, not promised).
- Testing: one New 3DS for now; a Luma 3DS for the real-UDS side; a second
  Aurora console is being sought. A rooted phone (or a PC) with a monitor-mode
  Wi-Fi adapter can capture Aurora's beacon to verify the hosting path without
  a second 3DS; even a plain Wi-Fi scanner shows the hidden network's BSSID and
  channel as a first smoke test.

## What UDS is

UDS ("nwm::UDS", 3dbrew *NWM Services*) is Nintendo's local-WLAN layer. One
console **hosts**: it runs the Wi-Fi chip as a soft access point and broadcasts
beacons that carry, in Nintendo vendor-specific tags, the network's identity, a
node (player) list, and up to 0xC8 bytes of application data. Other consoles
**scan** for those beacons, **connect** to the host as an ordinary 802.11
client, and then run a short **EAPoL logon** exchange over which the host
assigns each a 16-bit node id. After that, consoles exchange **data frames** on
numbered *data channels*, addressed to a single node or broadcast, encrypted
with AES-CCMP under a key both sides derive from the network and a shared
passphrase. There is no DHCP or IP: UDS data frames are their own protocol
above 802.11, identified by a Nintendo EtherType.

Download Play is a specific application of UDS: a well-known network
(`wlan_comm_id` 0x2810) on which the host broadcasts a child title's metadata
and then streams its CIA to joiners in fragments.

## The firmware mode

NWM uses the AR6014 firmware's AP/local-WLAN capability. Aurora's driver boots
`Main.type4` ("plus Special AP Mode" per GBATEK) for infrastructure today;
hosting UDS needs that same image plus the WMI commands that put the firmware
into AP mode and set the beacon's contents. **Those commands are not in the
ath6kl / Linux-3DS reference** (which only ever acts as a station), so they are
reverse-engineered from the console's own NWM module. The joining side reuses
the station path that already works, with UDS-specific connect parameters and
CCMP keys.

Whether the firmware will also pass **raw management frames** (for monitor mode
or hand-built beacons) to the host is unknown and must be answered from NWM
before any app-facing raw-802.11 feature is promised.

## Protocol reference

The on-air formats below are documented in the Citra/Azahar emulator source
(`src/core/hle/service/nwm/`, GPL-2.0, Citra/Azahar authors) and on 3dbrew. All
multi-byte fields are big-endian unless noted; sizes are exact and asserted in
that source.

### Identity constants

- Nintendo OUI for vendor tags: `00 1F 32`.
- Vendor tag `oui_type` values: Dummy 20, NetworkInfo 21, EncryptedData0 24,
  EncryptedData1 25.
- 802.11 tag ids used: SSID 0 (8 zero bytes, hidden), SupportedRates 1,
  DSParameterSet 2, TIM 5, CountryInformation 7, ERPInformation 42,
  VendorSpecific 221.
- Default beacon: interval 100 TU (1 TU = 1.024 ms), extra capabilities
  `0x0431` (from an o3DS XL capture), default channel 11, channels 1/6/11 only.
- Max nodes 16. Application data size 0xC8.

### NetworkInfo (0x108 bytes)

```
0x00  host_mac_address[6]
0x06  channel
0x07  unk1
0x08  initialized
0x09  pad[3]
0x0C  oui_value[3]            (00 1F 32)
0x0F  oui_type
0x10  wlan_comm_id (u32 BE)   game/app network id
0x14  id
0x15  pad
0x16  attributes (u16 BE)
0x18  network_id (u32 BE)
0x1C  total_nodes
0x1D  max_nodes
0x1E  pad[2]
0x20  pad[0x1F]
0x3F  application_data_size
0x40  application_data[0xC8]
```

### NodeInfo (40 bytes)

```
0x00  friend_code_seed (u64)
0x08  username[10] (u16 each, UTF-16)
0x1C  pad[4]
0x20  network_node_id (u16)
0x22  pad[6]
```

### Beacon vendor data

The node list and app data are serialized, MD5-checked, then AES-CTR encrypted
and split across the EncryptedData0/1 tags (first tag up to 0xFA bytes).

- `NetworkInfoTag`: TagHeader(2) + network_info[0x1F] + sha_hash[0x14] +
  appdata_size. The SHA-1 covers everything from the network_info field to the
  end of the tag, with sha_hash zeroed while hashing, result written back.
- Encrypted block = `BeaconData{ md5_hash[0x10]; bitmask(u16 BE) }` followed by
  one `BeaconNodeInfo{ friend_code_seed(u64 BE); username[10](u16 BE);
  network_node_id(u16 BE) }` (0x1E each) per node. The MD5 covers the block
  from `bitmask` onward (i.e. excluding the hash field); the hash is written to
  the first 16 bytes.
- **Beacon CTR** = the raw 16 bytes of
  `BeaconDataCryptoCTR{ host_mac[6]; wlan_comm_id(u32 LE); id; pad; network_id(u32 LE) }`
  (not hashed).
- **Beacon key**: a 16-byte constant inside NWM's code. The emulator stubs it
  with zeros (enough to talk to other emulators, rejected by real hardware).
  The real key is in the console's NWM module and is extracted the same way the
  firmware blobs are (see *The beacon key* below); never committed or embedded.

### Connection frames (station side, little-endian)

- `AuthenticationFrame{ auth_algorithm(OpenSystem=0); auth_seq(1 or 2);
  status(0) }` (6 bytes).
- `AssociationResponseFrame{ capabilities; status; assoc_id }` (6 bytes).

### EAPoL logon (big-endian), EtherType 0x888E

- `EAPoLNodeInfo` (0x28) = friend_code_seed(u64) + username[10](u16) + pad[4] +
  network_node_id(u16) + pad[6].
- `EAPoLStartPacket` (0x30): magic 0x0201, association_id(u16),
  connection_type (u8 LE: Client 1, Spectator 2), pad[3], node(EAPoLNodeInfo).
  Sent by a joiner to request a node id.
- `EAPoLLogoffPacket` (0x298): magic 0x0202, pad[2], assigned_node_id(u16),
  client_mac[6], pad[6], connected_nodes, max_nodes, pad[4],
  nodes[16](EAPoLNodeInfo). Sent by the host to assign the id and publish the
  node table.

### Data frames, EtherType 0x876D (SecureData)

- LLC/SNAP header (8 bytes): DSAP 0xAA, SSAP 0xAA, control 3, OUI 00 00 00,
  protocol(u16 BE) = 0x876D SecureData or 0x888E EAPoL.
- `SecureDataHeader` (14, big-endian): protocol_size(u16), pad[2],
  securedata_size(u16), is_management, data_channel, sequence_number(u16),
  dest_node_id(u16), src_node_id(u16). Payload size = protocol_size - 14.
- **CCMP**: AES-CCM with an 8-byte MIC. Nonce = priority(0) || sender_mac[6] ||
  00 00 00 00 || sequence_number(u16 BE). AAD uses frame-control mask 0x8FC7.
- **Data CCMP key** = AES-CTR encrypt of MD5(passphrase), with
  - key = AES keyslot **0x2D** normal key (hardware; the boot ROM sets keyX and
    keyY, and the hardware derives the normal key - Aurora selects the slot and
    runs the engine, as it does for 0x2C NCCH),
  - CTR = MD5 of
    `DataFrameCryptoCTR{ wlan_comm_id(u32 LE); network_id(u32 LE); host_mac[6];
    id(u16 LE) }`.
  The passphrase is supplied by the app (the "UDS passphrase"); libctru games
  pass their own. Open "no-encryption" UDS networks skip CCMP.

### Download Play (DLP)

A UDS network with `wlan_comm_id` 0x2810 on channel 0/1/6/11, data channels 1
(broadcast/beacon info) and 2 (client). Packets share a 0x10-byte header:

```
0x00  type ; mag0x02 ; pad(u16)
0x04  size (u16 BE, whole packet)
0x06  must_be_2 (u16 LE)
0x08  checksum (u32)
0x0C  packet_index ; resp_id[3]
```

Types: broadcast 1, auth 2, start_dist 3, distribute 4, finish_dist 5,
start_game 6. Content fragment size 1440, block length 182 fragments. The child
title id is `0x0004000100000000 | low32(program_id)`; its CIA (already
encrypted) is streamed in `distribute` fragments and installed through the CIA
path on the client.

- **Checksum**: a word-wise sum of the packet (checksum field zeroed), then
  mixed by a per-host seed with rotates/XOR (`GeneratePKChecksum`). The seed is
  `GenDLPChecksumKey(host_mac)` = AES-CTR of a buffer built from the host MAC
  XOR a 16-byte IV, under keyslot **0x39**.
- **Keyslot 0x39** keyY for DLP is **not** present when Aurora runs: the boot
  ROM sets keyX, and NATIVE_FIRM's ARM9 process sets the keyY only while it
  uses the slot. So DLP needs the keyY out of a **decrypted NATIVE_FIRM** dump,
  and the DLP network password out of the **Download Play module** dump
  (title `0004013000002802`). Both are dumped like NWM; never committed.

## The beacon key

NWM carries its own software AES (lookup tables at file offset 0x3D558 and
0x3D758 in a decrypted `.code`; key expansion near runtime 0x111924, encrypt at
0x12c9f4, decrypt at 0x12e618). Reverse-engineering locates the 16-byte beacon
key that the AES-CTR beacon encryption uses; Aurora reads it from the console's
own NWM module at firmware-copy time and stores it beside the firmware blobs
(SD:/Aurora/wifi), never in the repo. The data-frame CCMP key needs no such
extraction because keyslot 0x2D is a hardware slot the boot ROM fills.

## RE landmarks in NWM (decrypted .code, runtime = file + 0x100000)

NWM is **Thumb-2** code mapped at 0x100000. Found 2026-12-17, first with rizin
over `exclude/0004013000002D02.dec.code` (`rizin -a arm -b 16 -m 0x100000`),
then confirmed with a standalone Ghidra 12.1 headless decompile (the custom
command layouts below). A Thumb BL/BLX call-graph scanner was used to find
callers, since rizin's `aa` crashes on this blob.

- Software AES: tables 0x3D558 (sbox/fwd) and 0x3D758; key expansion
  `fcn@0x11192c` (wrappers 0x111924, 0x1101d8, 0x12022c), encrypt `fcn@0x12c9f4`,
  decrypt `fcn@0x12e618`.
- Nintendo OUI, continuous-scan SSID string and the 2.4 GHz channel frequency
  table sit together near 0x13d000; network/beacon templates at 0x13d4fd,
  0x13d504, 0x13d526 and 0x13e153.
- SecureData TX frame builder `fcn@0x11ebf4` (loads the 0x876D EtherType literal
  at 0x11ec3c, then frame helpers 0x11e698 / 0x11e67e).
- EAPoL TX frame builder `fcn@0x1379f0` (0x888E literal at 0x137ab8). Both
  frame builders feed the common "send LLC frame with EtherType" path
  `FUN_00117ec0`, which calls `FUN_0011e698` to write the LLC/SNAP + EtherType.

### The big finding: UDS uses NWM's **custom WMI command set**

UDS is **not** driven by the standard ath6kl commands Aurora already issues for
infrastructure (CONNECT 1, ADD_CIPHER_KEY 22, START_SCAN 7). NWM has its own
block of **custom WMI commands, ids 0x60 and 0x63-0x72** (96, 99-114), all sent
through one common sender:

- `wmi_send fcn@0x118140(dev, buf, cmd_id, sync_flag)`: writes `cmd_id` as a
  u16 at the WMI frame head (`strh`), `sync_flag` in {1,3} takes extra locks.
  It special-cases cmd 0x26 (38).
- Each command has a builder at 0x135ef4-0x136610 behind a validating wrapper
  at 0x13258a+. Builder -> command-id and payload shape, as read 2026-12-17
  (field names are inferred unless noted):
  - **0x60** - the unified "set network parameters" command (host and join).
    Exact payload decompiled below; it carries the network identity, a single
    <=0x20 variable field (the 16-byte data key), two u8 node counts, a role
    byte and a u16 entry list. (An earlier rizin note of "two 16-byte keys" was
    wrong; corrected from the Ghidra decompile below.)
  - **0x6f**, **0x6c** - 6-byte payload (a MAC address each).
  - **0x71** - 8-byte payload (two u32).
  - **0x70**, **0x6e** - 1-byte payload (a flag/index each).
  - **0x72** - the **frame-transmit** command (builder 0x136136): a fragmenting
    send of 0x21-byte records, 2-byte header (more-fragments flag, count).

The standard **scan still looks reusable**: UDS hosts emit ordinary 802.11
beacons, which the firmware reports through BSSINFO during a normal scan, so
Aurora's existing scan + IE parse should surface UDS networks (medium
confidence; verify on hardware). Only connect / key-install / data / host are
custom.

### Consequence for the plan

Because the join path is custom WMI (not the WPA2 CONNECT path), **stages 3 and
4 share machinery**: the same custom-command transport (`wmi_send` equivalent),
the same frame-TX command (0x72), the cmd-0x60 family, and the EAPoL/SecureData
builders. Implementing a minimal custom-WMI layer is the real first task, and it
serves both joining and hosting.

### The custom-command id list (Ghidra-confirmed 2026-12-17)

Decompiled with a standalone Ghidra 12.1 headless run - the `rea` Ghidra
provider rejects raw ARM on Windows, so this used `analyzeHeadless` with a
`GhidraScript` that decompiles the functions by address. wrapper -> builder ->
cmd id -> callers:

| cmd  | builder   | wrapper   | used by                      | payload                      |
|------|-----------|-----------|------------------------------|------------------------------|
| 0x60 | 0x136298  | 0x1326c8  | host 0x12957c, join 0x12bd5e | set network params (below)   |
| 0x62 | 0x136444  | 0x132754  | join (conn_type 1)           | commit (below)               |
| 0x63 | 0x1361fa  | 0x13268c  | join (conn_type 2)           | one u16                      |
| 0x65 | 0x136234  | 0x1326aa  | host                         | var + memcpy                 |
| 0x66 | 0x1363de  | 0x132736  | host                         | var + memcpy                 |
| 0x6c | 0x13602e  | ~0x1325e2 | host                         | 6-byte MAC                   |
| 0x6e | 0x136104  | 0x13262c  | host                         | 1 byte                       |
| 0x6f | 0x135ef4  | 0x132584  | host                         | 6-byte MAC                   |
| 0x70 | 0x1360ca  | 0x13260a  | host                         | 1 byte                       |
| 0x71 | 0x136082  | 0x1325e8  | host                         | 8 bytes (two u32)            |
| 0x72 | 0x136136  | 0x132666  | data TX 0x12a520             | frame transmit (fragmenting) |
| 0x64 0x67 0x69 0x76 0x23 | - | -       | set/get helpers              | various                      |

`wmi_send fcn@0x118140(dev, buf, cmd_id, sync_flag)` writes `cmd_id` as a u16
at the buffer head; `sync_flag` takes a lock before (1/3) and after (2/3) the
send. cmd 0x26 alone gets an AES path (a secured WMI command); the UDS commands
use `sync_flag` 0 - sent in the clear over the host/chip bus.

### cmd 0x60 payload (set network parameters) - exact

Builder 0x136298. The join/host handlers fill a connection struct at
`[ctx+0x10]` that maps almost 1:1 to this payload. Total size `0x38 + 2*N`:

```
0x00 u16   size/capacity      (validated 0x3e..0x7530)
0x02 u8    flag               0x03 u8  flag
0x04 u8    node count A (<=16) 0x05 u8  flag        0x06 u8 flag
0x07 3B    3-byte id field     (from struct+0x07)
0x0b u8    node count B (<=16)
0x0c u8    L = field length    (<=0x20)
0x0d ..    L bytes: the 16-byte data CCMP key (slot 0x0d..0x2c)
0x2d 3B    3-byte id field     (from struct+0x2d)
0x30 0x31 0x32 0x33  u8 x4 flags
0x34 u8    count               (<0x65)
0x35 u8    role/type           {0,1,2}
0x36 u8    flag
0x37 u8    N = entry count     (<0x0f)
0x38 N*u16 entry list          (from struct+0x38)
```

The 16-byte data key sits at 0x0d: NWM touches **no** AES MMIO itself, so it has
the key derived elsewhere (keyslot 0x2D, via a crypto service) and passes the
finished key here; the chip firmware does the CCMP. The **beacon key** is *not*
sent to the chip - NWM decrypts beacon node lists in software (AES tables at
0x3D558). High confidence; the one unconfirmed point is that 0x0d holds the
derived key rather than a passphrase - settle it from the service-layer
struct-fill or on hardware.

### Join and host sequences (decompiled)

High-level join `FUN_0012bd5e` (dispatched indirectly from the UDS service
table), with `connection_type = struct[0xc]`:

```
cmd 0x60 (set network params, with the data key)        // always
if connection_type == 1:  cmd 0x62 (commit)             // builder mixes consts
                                                        // 0x28009812 / 0xd83d2d0e
if connection_type == 2:  cmd 0x63 (one u16)
require connection_type < 3
```

The EAPoL logon and app data then run over **cmd 0x72** (the frame-transmit
command): a fragmenting send of 0x21-byte records, 2-byte header =
(more-fragments flag, record count). Host `FUN_0012957c` issues cmd 0x60 plus
0x62, 0x63, 0x65, 0x66, 0x6e, 0x6f, 0x70, 0x71.

`cmd 0x62` builder 0x136444 payload: `u16 @0; 3B @2; u32 @5; u8 @9; u16 @0x0a;
u8 @0x0c; u8 @0x0d; u8 @0x0e; u8 @0x0f = M; then M u16 entries @0x10`.

### Frame framing confirmed

`FUN_0011e698` builds the 802.11 data-frame body as **LLC/SNAP + EtherType**:
DSAP 0xAA, SSAP 0xAA, control 3, OUI 00 00 00, then the EtherType big-endian -
exactly what `src/os/Uds.c` and the existing `wifi_data_send` already produce.
SecureData TX builder 0x11ebf4 sets type 0x876D; EAPoL builder 0x1379f0 sets
0x888E; both go through the common send `FUN_00117ec0`. Incoming
association/node frames are handled by `FUN_00138710` (copies the peer MAC, adds
the node via 0x137ace, advances state by `[ctx+0xcc]` in {2,4,0x10}).

### Still to resolve from NWM

- Confirm cmd 0x60 offset 0x0d is the derived 16-byte data key (not a
  passphrase) and the exact `role` value for client - from the service-layer
  struct-fill (indirect-dispatched) or empirically on hardware.
- The cmd 0x72 0x21-byte record format for the EAPoL/SecureData payloads, and
  the receive-side EtherType demux that delivers app frames up.
- Whether the firmware exposes **raw management frames** at all.

## Plan (staged, each stop reviewed and hardware-checked)

1. **Protocol codec on the PC. [done 2026-12-17]** `include/uds.h` +
   `src/os/Uds.c`: MD5, AES-CTR (over Crypto.c's AES-128), the NetworkInfo
   image, beacon build/parse (node list with its MD5 and the NetworkInfo
   SHA-1), the SecureData/LLC plaintext framing, the data CCMP-key derivation
   (keyslot 0x2D key passed in for the test), EAPoL Start/Logoff build/parse,
   the CCMP nonce/AAD helpers (for reading captures; the firmware does CCMP),
   and the DLP checksum and seed. Host test `sdk/tests/host/test_uds.c`
   (`py sdk/tests/host/run.py uds`) with vectors generated independently in
   Python. Fully PC-verifiable, no console risk.
2. **The beacon key.** Extend `tools/nwm_extract.py` and the on-console
   firmware copy to read the 16-byte beacon key from NWM; store it beside the
   blobs. Verify the extractor on the PC.
3. **Join a UDS host (station).** [RE done 2026-12-17; see *RE landmarks*.]
   Reuse the working **scan** (UDS hosts beacon normally), but the connect is
   **not** the WPA2 path: it is NWM's custom WMI commands - a minimal
   custom-command transport (sender like NWM's 0x118140), then cmd 0x60
   (client role, with the derived data key + beacon key) + cmd 0x62, then the
   EAPoL logon and SecureData exchange over cmd 0x72 using the stage-1 codec.
   Stages 3 and 4 share this transport. First hardware test: Aurora joins a
   libctru-UDS homebrew host on the Luma 3DS and exchanges an app packet. Add a
   C-SDK/Auric app-facing API mirroring `udsSendTo`/`udsPullPacket`.
4. **Host a UDS network (AP mode).** Reverse and implement the AP-mode WMI
   commands; broadcast correct beacons; accept joiners (EAPoL Logoff, node
   table). First hardware test: a phone/PC monitor capture (or a plain scanner)
   sees Aurora's hidden network with the Nintendo OUI tags on ch 1/6/11; then a
   homebrew/Aurora client joins.
5. **App packets end to end.** Two Aurora consoles (or Aurora + homebrew) run a
   tiny multiplayer demo.
6. **Download Play** (after the two dumps and a second console): the DLP
   packet state machine over UDS, Aurora-to-Aurora app push first, then the
   Nintendo-compatible child-CIA path.

## Open questions / risks

- AP mode on AR6014 is undocumented outside NWM; isolating and proving the
  WMI commands is the main unknown, and needs on-hardware iteration like the
  original BMI/HTC bring-up.
- Raw management frames may not be exposed by the firmware at all.
- Timing: UDS beacons and the logon handshake run continuously; the current
  driver services the chip only during explicit operations. Hosting likely
  needs a core that keeps servicing the chip (beacon upkeep, accepting
  joiners), which is a bigger core change than the station path.
- Keeping UDS and infrastructure Wi-Fi from interfering (one radio, one
  firmware boot) - a session is one or the other at a time.

## Sources

Citra/Azahar emulator `src/core/hle/service/nwm/` and `.../dlp/` and
`src/core/hw/aes/key.h` (GPL-2.0, protocol/struct layouts and key-slot usage);
3dbrew *NWM Services*, *NWMUDS:* subpages, *Download Play*, *AES Registers*;
the console's own NWM module (beacon key, AP-mode WMI commands). The AES
keyslot facts (0x2D UDS data, 0x39 DLP/NFC, who sets keyX/keyY) are from
3dbrew *AES Registers* and smealum's 32C3 key table.
