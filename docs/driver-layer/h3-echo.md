# Hardware test H3: round trips through our own driver

*Code: `Nintendont/kernel/slippi_online/so_usbscan.c` (`h3_echo`), `so_eth_ax88179.c` (`rx_next`),
`tools/usbnet/h3_echo.py` (the PC side). Status: written, UNTESTED. No result yet.*

## What it answers

- Does receiving work: the chip's bulk-in transfers, and `rx_next` finding the frames in them?
- **How long a frame takes from the PC to the Wii and back**, through the chip, `/dev/usb/ven` and
  our code, with nothing else in the way. This includes the time the AX88179 holds received frames
  back before handing them over, the main latency risk of this path
  ([interface.md](interface.md)), measured under four of its bulk-in settings.
- How long a single send takes when it isn't back to back (the Wii answers one frame at a time, 60
  a second, as the game sends pads): H2's open question.

## What it does

With `test_usb_scan=3`, the Wii sets the AX88179 up as in H2, waits 1 s for the link to settle (H2
lost the first 0.39 s), then for 40 s answers every test frame the PC sends:

| Setting | Bulk-in queue (ctrl, timer low, timer high, size, gap) | From |
|---|---|---|
| A | 07 20 03 16 ff | Linux's for a 1000 Mbit link at high speed |
| B | 07 4f 00 12 ff | Linux's at start-up |
| C | 07 00 00 12 ff | B with the timer 0 |
| D | 00 00 00 12 ff | C with the control byte 0 |

10 s each. The timer's unit and the control byte's meaning aren't documented in the Linux driver;
C and D are guesses at "hand frames over at once". A setting that stops the chip receiving shows as
no answers for that setting (the Wii logs a timeout and goes on to the next).

The PC script sends a numbered 155-byte test frame 60 times a second (broadcast, Ethernet type
0x88b5, which nothing on a home network acts on) and times the Wii's answers. It is in the repo:
`tools/usbnet/h3_echo.py`.

**While H3 runs, the Wii shows a black or loading screen for about a minute**: the test runs at boot,
before the game is allowed on. That is expected. If it is still stuck after 3 minutes, turn the Wii
off and send the logs anyway.

## Set-up on the PC (once)

Wireshark (and with it Npcap) is already installed from H2. Python is already installed (the build
uses it). Add **scapy**, a Python package that sends and receives raw Ethernet frames through Npcap.

In the same **Git Bash** window you build in (the Windows Command Prompt works too), run:

```sh
python -m pip install scapy
```

It should end with `Successfully installed scapy-...`. Running it as `python -m pip` makes sure it
installs for the same Python that `python` starts.

Then check that it can see your network connection:

```sh
cd /c/Users/User/SlippWiiJamiesVersion
python tools/usbnet/h3_echo.py --list
```

It prints a table of interfaces. Find the PC's **wired** connection (usually its description says
Ethernet, or the name of the PC's network chip) and note the text in its **Name** column. If the list
is empty or there's a permission error, open Git Bash with *Run as administrator* and try again.

The PC must be wired to the same router as the Wii.

## Steps

1. Build and copy as before:
   ```sh
   cd /c/Users/User/SlippWiiJamiesVersion
   git pull
   sh tools/build.sh
   cp dist/sd/apps/SlippWii/boot.dol /e/apps/SlippWii/boot.dol
   ```
   (`/e/` is the SD card's drive letter, E:. Change it if yours differs, or copy in File Explorer.)
2. In `SD:\slippwii\config.ini`, change the line to:
   ```
   test_usb_scan=3
   ```
   Game on SD, replays off, Diagnostic Log on, as before. The AX88179 in the Wii with its cable to the
   router. Wireshark doesn't need to be open this time.
3. **Start the script before the Wii.** In Git Bash, with the name you noted:
   ```sh
   python tools/usbnet/h3_echo.py --iface "Ethernet"
   ```
   (Replace `Ethernet` with your connection's name. Without `--iface` it uses scapy's default, which is
   usually right.) It prints `sending 60 frames a second; boot the Wii now`.
4. Boot SlippWii and Melee. After the Wii's boot, the script starts printing `... sent, N answers`
   lines once a second. The Wii's screen stays black for about a minute meanwhile.
5. About 10 s after the answers stop, the script prints `done` and a table. If it never gets an answer,
   it gives up after 4 minutes (Ctrl+C stops it sooner).
6. Wait until Melee's menu appears, then turn the Wii off.
7. Send: **the script's output from `sent` down** (copy it from the Git Bash window), and
   `SD:\slippwii\logs\`.

Afterwards, set `test_usb_scan=1` (or delete the line).

## What to look for

The script's table: for each setting, how many answers came back and the round trip (median, 90th and
99th percentile, worst). The smaller and steadier, the better. Ideally one setting is clearly the
fastest without losing answers.

In the log:

```
usbscan: H3 A queue 07 20 03 16 ff: 0
usbscan: H3 A: T transfers, F frames (1 ..., 2 ..., 3 ..., 4+ ... a transfer), E echoed, O other, X errors, Y timeouts
usbscan: H3 A send us min ... avg ... max ...; ...
usbscan: H3 A turn us min ... avg ... max ...; ...
```

- `send`: one bulk-out at a time, not back to back (H2's open question).
- `turn`: from the moment a frame is in the Wii's memory to its answer being sent: the Wii's own part
  of the round trip. The rest is the chip, USB and the network.
- `frames ... a transfer`: more than 1 means the chip bundled frames, which means it held some back.
- `other`: frames that weren't H3's (other broadcasts on your network); fine.
- `timeouts`: no frame for 2 s: the setting may have stopped the chip receiving.

## Results

None yet.
