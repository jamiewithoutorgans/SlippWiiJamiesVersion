# Hardware test H2a: the first reads from the AX88179

*Code: `Nintendont/kernel/slippi_online/so_usbscan.c` (`ax_probe`). Status: run once, 2026-11-30
(below).*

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

### 2026-11-30: the AX88179 (and a USB flash drive), game on SD, replays off

Commits `2ccbc51` (H2a) and `2dbcfc2` (Triforce support removed), built with devkitARM on Windows.

```
50.159 usbscan: ax usb 9 [02 00 00] 904 us
50.160 usbscan: ax status 9 [06 00 00] 903 us
50.161 usbscan: ax mac 14 [00 05 1b] 910 us
50.162 usbscan: ax phy 10 [00 00 00] 912 us
```

- **The kernel can talk to the chip.** All four vendor control reads worked, with the layout of
  Nintendont's `usb.c` and `wValue`/`wIndex` passed as native (big-endian) numbers.
- **A control read's result is the data length plus 8** (9, 9, 14, 10 for 1, 1, 6, 2 bytes): IOS
  counts the 8-byte setup packet. A driver checking "did I get N bytes" must expect N + 8.
- **`usb` = 0x02: high speed**, as H1c's descriptors said.
- **`status` = 0x06: bit 0x04 is set**, which Linux reads as a UA2 chip (`ax88179_led_setting()`).
  Bit 0x02's meaning isn't in the Linux driver. AX88179 or AX88179A is still open.
- **`mac` starts `00 05 1b`**: a real maker prefix (not zero, not all-ones, not multicast). The rest
  isn't logged.
- **`phy` = 0x0000: no link reported.** Expected before set-up: Linux powers the PHY up in
  `ax88179_reset()` (`AX_PHYPWR_RSTCTL`), and H2a writes nothing. Unconfirmed whether a cable was
  plugged in for this run.
- **One control request takes about 0.9 ms** (903 to 912 us, very steady), from asking IOS to the
  answer, the timer's set-up included. That is a control transfer (setup, data and status stages),
  not the bulk transfer packets will use, so it is a hint about the cost of `/dev/usb/ven`, not
  H2's answer. For comparison, IOS's `sendto` takes about 2 ms (docs/FINDINGS.md).
