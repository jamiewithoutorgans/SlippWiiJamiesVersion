# Hardware test H2a: the first reads from the AX88179

*Code: `Nintendont/kernel/slippi_online/so_usbscan.c` (`ax_probe`). Status: written, UNTESTED. No
result yet.*

## What it answers

- Can the kernel talk to the chip itself? H1 only got answers from IOS, which already knew the
  descriptors. These are the first requests that reach the AX88179.
- How long one USB control request takes through `/dev/usb/ven`: the first measure of the cost of
  our path. (A control request isn't a bulk transfer, so this is a hint, not H2's answer.)
- Which chip this is: Linux reads `GENERAL_STATUS` bit 0x04 to tell the AX88179's UA1 and UA2
  revisions apart. Upstream Linux has no register for the AX88179A, so that question may stay open.
- Whether the PHY sees a cable link before the chip is set up.

## What it does to the Wii and the adapter

The same as H1 (device list, descriptors), and then, for a `0b95:1790` only, four vendor control
**reads**. Nothing is written to the chip. The reads are the ones Linux's
`drivers/net/usb/ax88179_178a.c` makes, re-implemented here:

| Log name | Request | What | Linux function |
|---|---|---|---|
| `usb` | MAC register 0x02, 1 byte | USB link: 0x02 high speed, 0x04 super speed | `ax88179_link_reset()` |
| `status` | MAC register 0x03, 1 byte | bit 0x04: UA2 chip if set, UA1 if clear | `ax88179_led_setting()` |
| `mac` | MAC register 0x10, 6 bytes | the MAC address; **only its first 3 bytes (the maker) are logged** | `ax88179_get_mac_addr()` |
| `phy` | PHY 3, register 0x11, 2 bytes | link 0x0400, 100M 0x4000, 1000M 0x8000, full duplex 0x2000 (little-endian: the log shows the low byte first) | `ax88179_link_reset()` |

Each request is sent asynchronously with a 100 ms IOS timer, so a chip that doesn't answer can't hang
the boot (Nintendont's `usb.c` waits for ever). After the first request with no answer, H2a stops.

H1b's experiments (the order of requests, the resume) are gone: they were answered.

## Steps

The same as H1 ([h1-usb-scan.md](h1-usb-scan.md)):

1. `git pull`, `sh tools/build.sh`, copy `dist/sd/apps/SlippWii/boot.dol` to `SD:\apps\SlippWii\`.
2. `test_usb_scan=1` stays in `SD:\slippwii\config.ini`. Game on SD, replays off, Diagnostic Log on.
3. **Plug an Ethernet cable from the AX88179 to your router** (new for H2a: the `phy` read shows
   whether the PHY sees the link). The AX88179 alone in the Wii.
4. Boot Melee, wait 30 seconds at the menu, turn the Wii off, send `SD:\slippwii\logs\`.

## What to look for

```
usbscan: ax usb R [b0 b1 b2] T us
usbscan: ax status R [..] T us
usbscan: ax mac R [m0 m1 m2] T us
usbscan: ax phy R [lo hi ..] T us
```

- `R` is the request's result: the number of bytes read (1, 1, 6, 2) if it worked, < 0 if not,
  `-1000` if the chip didn't answer within 100 ms.
- `usb` should read `02` (high speed).
- `mac`'s three bytes should be an ASIX or a reseller's prefix (not `00 00 00` or `ff ff ff`).
- `T` is how long each request took, logging aside.
- If every request fails with the same error, the request layout (usb.c's) or the byte order of
  `wValue`/`wIndex` may be wrong for IOS: the log says which.

## Results

None yet.
