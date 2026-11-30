# Hardware test H2: setting the AX88179 up and sending

*Code: `Nintendont/kernel/slippi_online/so_eth_ax88179.c` (the driver), `so_eth.c` (USB requests),
`so_usbscan.c` (`h2_send`). Status: run once, 2026-11-30 (below).*

## What it answers

- Does our set-up of the chip work: the PHY powered, a link negotiated, frames going out?
- How long one bulk transfer of a 155-byte frame (the size of a pad datagram on the wire) takes
  through `/dev/usb/ven`: the number to compare with IOS's `sendto`, about 2 ms (docs/FINDINGS.md).
- Do the frames reach the network intact and in order (Wireshark on a PC)?

## What it does to the Wii and the adapter

With `test_usb_scan=2`, after H1's scan and H2a's reads:

1. **Sets the AX88179 up** with the steps of Linux's `ax88179_reset()`: powers the PHY up, selects
   the clocks, reads the MAC address, sets the receive filter (our address and broadcast) and the
   bulk-in queue, then waits up to 5 s for the PHY to find a link, and sets the medium mode for the
   link's speed (`ax88179_link_reset()`). This is the first test that **writes** to the chip. It only
   writes the chip's working registers, not its EEPROM, so these settings are gone once the adapter
   loses power (as with Linux's own set-up of it).
2. **Sends 1000 broadcast frames** back to back: 155 bytes each, Ethernet type `0x88b5` (IEEE's
   "local experimental" type, which nothing on a home network acts on), the text `SLPWII H2 `, then
   the frame's number from 0 to 999. Each transfer is timed.

It takes a few seconds at boot (the chip's set-up is about 0.7 s, then the link). Every USB request
has a 100 ms timeout, so a chip that stops answering can't hang the Wii.

## Wireshark, on a PC (once)

Wireshark shows what reaches the network.

1. On the PC, open <https://www.wireshark.org/download.html> and download **Windows x64 Installer**.
2. Run it and keep the defaults. When it offers **Npcap**, install it (Wireshark needs it to
   capture); keep Npcap's defaults too.
3. The PC must be on the same network as the Wii, best **wired to the same router** (some Wi-Fi
   access points drop frames of an unusual type).

## Steps

1. On the PC: `git pull`, `sh tools/build.sh`, copy `dist/sd/apps/SlippWii/boot.dol` to
   `SD:\apps\SlippWii\`.
2. In `SD:\slippwii\config.ini`, change the line to:
   ```
   test_usb_scan=2
   ```
   Game on SD, replays off, Diagnostic Log on, as before.
3. The AX88179 in the Wii with its **Ethernet cable to the router**.
4. **Start the capture before the Wii boots.** Open Wireshark. On its start page, double-click the
   PC's network connection (the one whose little graph moves, usually "Ethernet"). In the bar at the
   top that says *Apply a display filter*, type:
   ```
   eth.type == 0x88b5
   ```
   and press Enter. The list goes empty: it will only show H2's frames.
5. Boot SlippWii and Melee. Wait 30 seconds at the menu. In Wireshark, frames should appear a few
   seconds after the game starts; the bottom bar shows *Displayed: N*.
6. Stop the capture (the red square). **Save only H2's frames:** *File → Export Specified Packets…*,
   at the bottom choose **All packets: Displayed**, *Save as* **Wireshark/tcpdump/... - pcap**, name
   it `h2.pcap`. (Only the displayed frames are saved, so nothing else from your network is in it.)
7. Turn the Wii off. Send `SD:\slippwii\logs\` and `h2.pcap`.
8. **Quick offline check** (for the Triforce removal): play one short offline game and say whether
   anything was off.

Afterwards, set `test_usb_scan=1` (or delete the line) and put your old `boot.dol` back if you like.

The frames carry the adapter's MAC address as their source. That stays out of the docs; only its
first 3 bytes (the maker) go in the log.

## What to look for

In the log:

```
ax88179: PHY status XXXX after T ms
usbscan: H2 start R in T ms: S Mbit full duplex, out 03 max 512, mac 00:05:1b
usbscan: H2 N of 1000 frames (163 bytes) sent, E errors (last X), results a b c
usbscan: H2 us min A avg B max C; under 0.5 1 2 3 5 ms, more: ...
```

- `start 0` with `100 Mbit` (or `1000`) means the set-up and the link worked. `start 1`: no link
  in 5 s (the cable, or the PHY). `start` < 0: a register write failed; the number says how.
- `results a b c`: what IOS answered for the first three transfers (probably the byte count).
- The times: the cost of one send through our path. Compare with IOS's `sendto`, about 2 ms.

In Wireshark: 1000 frames, numbered 0 to 999 in bytes 24 to 27 of each, none missing.

## Results

### 2026-11-30: AX88179 to a gigabit router, Wireshark on a wired PC

Commits `dc7bda9` and `11deb8c`, built with devkitARM on Windows. The boot and the game ran
normally, and an offline game afterwards played smoothly (the Triforce removal's check).

```
52.509 ax88179: PHY status a400 after 2300 ms
52.514 usbscan: H2 start 0 in 3045 ms: 1000 Mbit full duplex, out 03 max 512, mac 00:05:1b
53.514 usbscan: H2 1000 of 1000 frames (163 bytes) sent, 0 errors (last 0), results 163 163 163
53.514 usbscan: H2 us min 797 avg 991 max 995; under 0.5 1 2 3 5 ms, more: 0 1000 0 0 0 0
```

- **The set-up works.** The PHY found a link after 2.3 s (PHYSR `a400`: link, 1000 Mbit, full
  duplex); the whole start, with Linux's 0.7 s of pauses, took 3.0 s.
- **Every transfer was accepted**, and IOS answers a bulk transfer with its byte count (163: the
  155-byte frame and the chip's 8-byte header).
- **A transfer took about 1 ms, very steadily** (797 to 995 us; 1000 back to back took exactly
  1.000 s). So regular a number looks like IOS completing bulk transfers on 1 ms USB frame
  boundaries rather than like work taking 1 ms. That is a guess. These were back to back, each
  started right after the last finished; a lone send, as the game makes one a frame at a random point
  in the USB frame, may take anywhere up to that. A paced test (H2b) measures that.
- **Wireshark caught frames 388 to 999**: 612 frames, all of them, in order, intact (155 bytes,
  broadcast, type 0x88b5, the right text and numbers), about 1 ms apart on the PC too.
  **Frames 0 to 387 never arrived**: the first 0.39 s after the PHY reported its link. The likely
  reason is that the link wasn't passing traffic yet (the router's port, or the chip's), though the
  PHY said it was up. Our path should wait a little after the link comes up before it counts on
  sending, and its DHCP will retry anyway. H2b checks with a pause after the link.
- For comparison only (different measures): IOS's `sendto` takes about 2 ms, after about 0.8 ms in
  the sender's queue (docs/FINDINGS.md). Nothing here says yet how much sooner a pad reaches the
  opponent on our path; that needs H3 and then real games through `tools/sweep/`.
