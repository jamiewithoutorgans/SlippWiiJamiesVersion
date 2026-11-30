# Hardware test H1: what the Wii's USB stack shows

*Code: `Nintendont/kernel/slippi_online/so_usbscan.c`. Status: written, UNTESTED. No result yet.*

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

None yet.
