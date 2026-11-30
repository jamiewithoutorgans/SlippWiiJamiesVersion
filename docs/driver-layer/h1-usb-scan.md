# Hardware test H1: what the Wii's USB stack shows

*Code: `Nintendont/kernel/slippi_online/so_usbscan.c`. Status: answered by H1c (2026-11-30, below).*

## What it answers

Whether IOS's `/dev/usb/ven` lists a USB LAN adapter that IOS has no driver for (the AX88179,
`0b95:1790`), and what its descriptors look like through IOS: interface class, endpoints, and the
byte order IOS gives multi-byte fields in. Everything else in
[feasibility.md](feasibility.md) depends on the first answer.

## What it does to the Wii

With `test_usb_scan=1` in the config, once at start-up, the kernel asks `/dev/usb/ven` for its
device list. For each device except IOS's own LAN adapter (`0b95:7720`), it then makes the same two
requests USB storage already makes of every device: resume it, and read its descriptors. It sends
nothing to any device and changes no setting. Without the line in the config, nothing changes.

It does nothing when USB storage is running (the game loaded from USB, or replays on), because
USB storage keeps its own device list request open. The log says so if that happens.

## Steps

1. **Build this branch** on Windows: `git checkout driver-layer`, then `sh tools/build.sh`
   ([BUILDING.md](../BUILDING.md)). Copy `dist/sd/apps/SlippWii/boot.dol` over the one on the SD
   card. Keep the old `boot.dol` to put back afterwards.
2. **Config:** add this line to `SD:/slippwii/config.ini` (create the file if it isn't there):
   ```
   test_usb_scan=1
   ```
3. **Loader settings:** game on **SD**, **replays off**, **Diagnostic Log on**.
4. **Run 1, AX88179 alone:** plug the AX88179 into the Wii (no other USB device), start SlippWii,
   boot Melee and wait at the main menu for 30 seconds. Then turn the Wii off.
5. **Run 2, both adapters** (only if you have the RVL-015 or the A1277): the same, with both
   plugged in.
6. **Run 3, with a USB drive** (optional): the AX88179 plus any USB drive, still loading from SD.
7. Send back `SD:/slippwii/logs/` (each run leaves a `log-N.txt`; `newest.txt` names the newest).
   The lines needed start with `usbscan:`.

Afterwards, delete the `test_usb_scan=1` line and put the old `boot.dol` back.

## What to look for

The lines start with `usbscan:`. To keep the kernel within its memory (its code and data regions
each have about 2 KB free), the Wii only dumps IOS's answer in hex and the descriptors are decoded
on a PC afterwards.

- `usbscan: ven F queue Q`: `/dev/usb/ven` opened (F >= 0).
- `usbscan: N devices, T us`: how many devices IOS lists. If the AX88179 is plugged in and no line
  with `0b95:1790` follows, IOS hides it and the plan has to change.
- `usbscan: K 0b95:1790 id ... resume R T us, params P T us`: one device, and how long each IOS call
  took (a first measure of what a `/dev/usb/ven` call costs). `params` >= 0 means its descriptors
  came back.
- Four lines `usbscan: 000 ...` to `usbscan: 090 ...`: the 192 bytes IOS answered, in hex. The
  descriptors start at byte 20 (0x14). They show the interface class and endpoints, and the byte order
  IOS gives multi-byte fields in (a VID of `0b95` stored as `0b 95` is big-endian, `95 0b` little).
- `skipped, USB storage is on`: load the game from SD and turn replays off, then run again.
- `no list after ...`, a negative number, or a boot that hangs: report it, with the last lines of the
  log.

## Results

### H1, 2026-11-30: the AX88179 alone, game on SD, replays off

Commit `5c78f4c`, built with devkitARM on Windows. The boot and the game ran normally.

```
94.349 usbscan: ven 4 queue 133
94.349 usbscan: 1 devices, 101 us
94.349 usbscan: 0 0b95:1790 id e71f0021 resume -4 37 us, params -4 36 us
94.349 usbscan: done
```

- **IOS lists the AX88179** (`0b95:1790`) in `/dev/usb/ven`'s device list, which answered in 0.1 ms.
  So unknown 1 in feasibility.md is answered: yes, it shows up.
- **But IOS refused both requests about it** with `-4` (IOS's `IPC_EINVAL`, if the kernel's codes are
  libogc's), each in under 40 us: IOS rejected them without reaching the device. So no descriptors.
- The device id `e71f0021`: if IOS packs ids as Dolphin's emulation does (a byte, an index, a 16-bit
  number), that is index 0x1f and number 0x21. Unverified.

What H1 did differently from libogc's `usb.c`, which homebrew uses successfully with this interface:
it never asked `GETVERSION` (libogc asks it first and goes on only on `0x50001`), and its buffers were
on the online heap rather than the IOS heap. The requests' layouts are the same as libogc's.

### H1b: what it changes

The same steps and config line as H1. It now:

1. asks `GETVERSION` first and logs IOS's answer (`usbscan: version 0 00050001` expected);
2. asks for each device's descriptors right after the list, before `ATTACHFINISH`, with no resume
   (`usbscan: K vid:pid id ... token ..., params P`);
3. logs `ATTACHFINISH`'s result (`usbscan: attach finish A`);
4. then resumes and asks again, as H1 did (`usbscan: K vid:pid resume R, params P`).

Its buffers are on the IOS heap, where `usbstorage.c` keeps its own. Any `params` of 0 or more is
followed by the hex dump.

### H1b, 2026-11-30: the AX88179 alone, game on SD, replays off

Commit `de4b0b0`, built with devkitARM on Windows. The boot and the game ran normally.

```
55.366 usbscan: H1b ven 4 queue 132
55.366 usbscan: version 0 00050001
55.366 usbscan: 1 devices, 64 us
55.366 usbscan: 0 0b95:1790 id e71f0021 token 00210001, params -4
55.366 usbscan: attach finish 0
55.367 usbscan: 0 0b95:1790 resume -4, params -4
55.367 usbscan: done
```

- `GETVERSION` answers `0x50001`, as libogc expects, and `ATTACHFINISH` succeeds.
- The AX88179's descriptors are refused with `-4` before `ATTACHFINISH` and after it, with or without
  a resume, and with the buffers on the IOS heap. So neither the missing `GETVERSION`, the order, nor
  where the buffers are explains H1.
- The same id as in H1 (`e71f0021`), and token `00210001`.

### H1b run 2, 2026-11-30: the AX88179 and a USB flash drive, game on SD, replays off

The same build. The boot and the game ran normally.

```
64.872 usbscan: H1b ven 4 queue 132
64.872 usbscan: version 0 00050001
64.872 usbscan: 2 devices, 64 us
64.872 usbscan: 0 0b95:1790 id e71f0022 token 00220001, params -4
64.873 usbscan: 1 abcd:1234 id e71e0021 token 00210001, params -4
64.873 usbscan: attach finish 0
64.873 usbscan: 0 0b95:1790 resume -4, params -4
64.873 usbscan: 1 abcd:1234 resume -4, params -4
64.873 usbscan: done
```

- The drive is refused the same way, so it isn't the adapter.
- **Cause (found in the code after this run): our input buffer was misaligned.** In `so_usbscan.c`'s
  `Io` struct, the input `in` followed the 32-byte `struct ipcmessage` and 16 bytes of `queue_slots`,
  at offset 0x270: 16 bytes off a 32-byte boundary. IOS wants 32-byte-aligned buffers, and `-4` is
  `IPC_EINVAL` (Nintendont's own `usb.c` returns it for an unaligned transfer buffer). Every request
  that read `in` failed; every one that only wrote the aligned outputs (the list at 0, GETVERSION's
  answer at 0x180) worked. H1's input buffers had the same flaw.
- Ids: both have the top byte e7; the second byte counts down from 0x1f as devices are added (0x1f,
  0x1e), the low 16 bits are the token's high half.

### H1c: the fix

Every buffer IOS reads or writes is now 32-byte aligned on its own (offsets 0, 0x180, 0x240, 0x260,
0x280, checked with the compiler). Otherwise H1b unchanged; the log's first line says `H1c`. Same steps;
the run with the AX88179 alone is enough, the drive beside it is a useful check.

### H1c, 2026-11-30: the AX88179 and a USB flash drive, game on SD, replays off

Commit `7e9b301`, built with devkitARM on Windows. The boot and the game ran normally. Both devices'
descriptors came back (`params 0`) before and after `ATTACHFINISH`; the dumps were identical both
times. Resume still answers `-4` with the aligned buffer, but the descriptors don't need it
(`usbstorage.c` ignores its result too).

Decoded on a PC (descriptors from byte 20, each padded to 4 bytes; multi-byte fields big-endian):

| | AX88179 `0b95:1790` | flash drive `abcd:1234` (a check) |
|---|---|---|
| device | bcdUSB 0x0210, class 00/00/00, ep0 64, bcdDevice 0x0200, **3 configurations** | bcdUSB 0x0200, bcdDevice 0x0100, 1 configuration |
| config 1 | 46 bytes, 1 interface, attributes a0, 100 mA | 32 bytes, 1 interface, 100 mA |
| interface 0 | class **ff/ff/00** (vendor), 4 endpoints | class 08/06/50 (mass storage, bulk-only) |
| endpoints | 0x81 interrupt, 16 bytes, interval 11 (128 ms at high speed); 0x82 bulk in 512; 0x03 bulk out 512; 0x05 bulk out 512 | 0x01 bulk out 512; 0x81 bulk in 512 |

The drive decodes as an ordinary mass-storage device, which checks the decoding.

What it means:

- The Wii's `/dev/usb/ven` lists the AX88179 and answers requests about it from the kernel. Unknown 1
  in feasibility.md is answered: our own driver can reach it.
- It runs at USB 2.0 high speed (512-byte bulk packets).
- IOS gives multi-byte descriptor fields big-endian (the VID's bytes are `0b 95`).
- The original AX88179, which Linux's driver (`drivers/net/usb/ax88179_178a.c`) was written for, has
  3 endpoints (0x81, 0x82, 0x03). This one has a 4th (0x05 bulk out) and 3 configurations, and
  bcdDevice 0x0200: probably the newer AX88179A, which ASIX sells under the same ID. Unverified; the
  chip's own version register can say, once the driver reads registers. IOS shows configuration 1
  (the vendor one).
- An adapter and a drive can be listed together while USB storage is off (unknown 2, in part).
- Not measured: how long each request takes (H1c logs none); that is H2's job.
