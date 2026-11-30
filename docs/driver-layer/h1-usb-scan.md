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

- `usbscan: device list: N`: how many devices IOS lists. If the AX88179 is plugged in and no
  `0b95:1790` line appears, IOS hides it and the plan has to change.
- `usbscan: device K: ... 0b95:1790 ...`, followed by its `interface` and `endpoint` lines. We
  expect one vendor-class interface (`ff/ff/00`) with an interrupt-in, a bulk-in and a bulk-out
  endpoint.
- `idVendor [0b 95]` means IOS gives fields big-endian, and `[95 0b]` means it passes the USB
  little-endian bytes through.
- The `us` numbers after `resume` and `descriptors`: a first measure of what one `/dev/usb/ven` call
  costs.
- Any `no device list`, `refused` or a boot that hangs: report it, with the last lines of the log.

## Results

None yet.
