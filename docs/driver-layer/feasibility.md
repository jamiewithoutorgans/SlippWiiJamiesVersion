# Our own network path for more USB LAN adapters: feasibility

*Status: research only, 2026-11-30. Nothing here has run on a Wii. Every claim about IOS or USB
behaviour below is UNTESTED until hardware results say otherwise.*

## The goal

Let a Wii play online with USB Ethernet adapters other than the two that work today (the Nintendo
RVL-015 and the Apple A1277 after it is reprogrammed). USB 2.0, 100 Mbit is enough. Latency comes
first: online play waits on the network every frame, so a late packet shows as stutter.

## Why there is no driver to extend

SlippWii never talks to the adapter. Every packet goes through IOS, the Wii's system software:

| What | Where | IOS call |
|---|---|---|
| Network start-up, IP set-up from *Wii Settings* (DHCP or static) | `Nintendont/kernel/net.c` `NCDInit()`, from `main.c` | `/dev/net/kd/request` NWC24 start-up, `/dev/net/ip/top` `SO_STARTUP`, `/dev/net/ncd/manage` MAC address |
| The game socket: one UDP socket for matchmaking (ENet) and then netplay, with a sender thread and a receive thread | `slippi_online/so_socket.c` | `SO_SENDTO`, `SO_RECVFROM` |
| One TCP connection, used by TLS for the WebSocket to Slippi's matchmaking server | `slippi_online/so_tcp.c`, used by `so_tls.c`, used by `so_mm_ws.c` | `SO_SOCKET`, `SO_FCNTL`, `SO_CONNECT`, `SO_SENDTO`, `SO_RECVFROM` |
| DNS | `so_socket.c` `so_resolve()` | `SO_GETHOSTBYNAME` |
| This console's IP | `so_socket.c` `so_local_ip()` | `SO_GETHOSTID` |

IOS has the USB Ethernet driver built in. It only accepts Nintendo's adapter ID, which is why the
A1277 works once a tool rewrites its EEPROM to report that ID. That driver is closed and signed,
so it can't be given new chips.

So an adapter IOS doesn't know needs a path that doesn't use IOS's network stack at all: our own
USB driver, under our own small IP stack, offered behind the same functions `so_socket.h`,
`so_tcp.h`, `so_resolve()` and `so_local_ip()` give today. TLS, WebSocket, ENet and STUN sit above
those functions and stay as they are.

## Why it may also lower latency

`docs/FINDINGS.md` (Wii 2026-11-19 runs): a `sendto` takes about 2 ms inside IOS and the cost is
per datagram, not per byte. Nothing tried inside the kernel moved it. FINDINGS says "going lower
means going round IOS's sockets. Nobody has tried that."

Our path would still make one IOS call per USB transfer (`/dev/usb/ven`), but it would skip IOS's
socket layer, its IP stack and its own driver. That this is faster is a guess. It has to be
measured against `main` with `tools/sweep/` before anyone says so.

## The pieces

```
 so_socket.h / so_tcp.h / so_resolve / so_local_ip      (unchanged API)
          |                                    |
   IOS path (today, unchanged)          our path (new)
   /dev/net/ip/top                      netstack: UDP, TCP client, DHCP, DNS, ARP, IPv4
                                                |
                                         eth driver interface
                                         |        |        |
                                      CDC-ECM   ASIX    Realtek ...
                                                |
                                          /dev/usb/ven (Nintendont/kernel/usb.c)
```

**Choosing the path.** The IOS path is used whenever it works, so nothing changes for RVL-015 and
A1277 players. Our path is tried only when IOS has no wired link and `/dev/usb/ven` shows an
adapter we have a driver for. When to decide this (before or instead of `NCDInit()`) is an open
question; see "Unknowns".

**The driver interface** (a proposal, to be agreed before code):

- `match(vid, pid, class info)`: does this driver take the device?
- `init(dev, mac_out)`: reset, read the MAC, set receive filtering (our MAC, broadcast), start.
- `tx_wrap(frame, len)`: add the chip's per-frame header in place (ASIX: 4 bytes; RTL8152: a TX
  descriptor; CDC-ECM: none), into headroom left in the preallocated buffer, so there is no copy.
- `rx_next(buf, len, &off)`: walk the frames in one bulk-in transfer (ASIX and Realtek pack several
  frames per transfer, each with its own header; CDC-ECM has one frame per transfer).
- `link_up(dev)`: link status from the interrupt endpoint or a register.

**The netstack**, kept small:

- Ethernet framing, ARP (a small cache with the gateway and the opponent), IPv4 (no fragments sent;
  received fragments dropped and counted), UDP, an ICMP echo reply.
- DHCP client. Static settings from *Wii Settings* would mean reading IOS's network config file;
  see the questions below.
- DNS client (A records, one server from DHCP).
- A TCP client: one connection, active open only, no listen, a small fixed window. It only carries
  the matchmaking WebSocket. It is the largest piece.

**The packet path rules** (from CLAUDE.md): preallocated, 32-byte-aligned buffers in the online
arena; no malloc, sleep or busy wait; at most one copy per frame. Sending: the caller builds the
datagram into the headroom of a TX slot, as `so_socket.c` already copies into `TxSlot`, and the
sender thread hands that same buffer to the USB bulk-out call. Receiving: a thread stays blocked
in a bulk-in read, the way `ReceiveThread` stays blocked in `recvfrom` today, and parses headers in
place. The one copy is into the existing `RxSlot` ring.

## Building here

The cloud session that wrote this can't reach devkitPro's servers, so it can't build `boot.dol`.
It compile-checks changed kernel files with Debian's `arm-none-eabi-gcc` 13.2 and the kernel's
flags, and runs the host unit tests. A real build is `sh tools/build.sh` on Windows (BUILDING.md).

## Unknowns (each needs a Wii)

1. **Can `/dev/usb/ven` see the adapter?** IOS58's `/dev/usb/ven` lists devices that IOS's other
   modules haven't claimed. We assume a non-Nintendo Ethernet adapter shows up there; that is
   unverified. One hint that it does: `usbstorage.c` skips `0b95:7720` (IOS's own adapter) when it
   walks that list for a drive, so IOS's adapter is listed there even while IOS's driver uses it.
   **Answered by H1c (2026-11-30): yes.** The AX88179 is listed and its descriptors come back from
   the kernel (H1 and H1b's `-4` was a misaligned buffer of ours). See [h1-usb-scan.md](h1-usb-scan.md). If IOS hands CDC-class devices to some other module, CDC-ECM is out. This is test H1
   and it decides everything else.
2. **Sharing `/dev/usb/ven` with USB storage.** `usbstorage.c` already owns the device-change
   query (`GETDEVICECHANGE`/`ATTACHFINISH`, its own thread) for games loaded from a USB drive. Our
   driver must read the same device list rather than start a second query. Untested with both
   plugged in.
3. **Cost of a USB transfer through `/dev/usb/ven`.** Unknown; it replaces the ~2 ms `sendto`.
   Test H2 times a bulk-out of a 113-byte frame.
4. **Is a blocking bulk-in read safe to leave pending for minutes?** Asynchronous IOS socket
   requests froze the console (FINDINGS, M2). `usbstorage.c` makes asynchronous `/dev/usb/ven`
   calls without that problem, but those are not bulk reads.
5. **Should IOS networking start at all on our path?** If `NCDInit()` runs with no adapter IOS
   knows, it may wait or fail slowly. Untested.
6. **Memory.** The online arena is 512 KB (`so_alloc.h`), already holding the socket rings (about
   72 KB), TLS, ENet and matchmaking. Our path needs RX transfer buffers (2 to 4 KB each with
   Realtek/ASIX packing kept small), TCP buffers (a few KB) and small tables. Its peak use should
   be read from `SoAllocStats` on hardware.
7. **CPU.** One 243 MHz ARM runs everything. Our IP stack does less than IOS's, but it now runs in
   our threads, at our priorities.

## Which chips first

The first driver is for the adapter that can be tested: an **ASIX AX88179, `0b95:1790`, bcdDevice
0200** (reported 2026-11-30 from Windows Device Manager). It is a USB 3.0 gigabit chip; on the
Wii it runs at USB 2.0 high speed. Things to check for it:

- It packs several received frames into one bulk-in transfer, with the frame headers at the end
  of the transfer, and the chip's bulk-in settings control how long it waits to fill a transfer.
  For latency those must be set so it never holds a frame back. Reference: Linux
  `drivers/net/usb/ax88179_178a.c`, `ax88179_reset()` (the bulk-in queue settings) and
  `ax88179_rx_fixup()`.
- ASIX also sells a newer AX88179A under the same ID. H1c showed bcdDevice 0x0200, 3 configurations
  and a 4th endpoint (0x05 bulk out), which suggests the A; its version register should confirm it
  before anything is written to it.

Then, ranked by how simple the driver is and how common the adapter is:

1. **CDC-ECM** (USB class 2, subclass 6): one standard driver for many adapters, no
   vendor registers. Reference: Linux `drivers/net/usb/cdc_ether.c`, `usbnet_cdc_bind()`.
2. **ASIX AX88772A/B/C under their own IDs**: the same chip family IOS supports, so its timing is
   already known on a Wii. Reference: Linux `drivers/net/usb/asix_devices.c`, `ax88772_bind()` and
   `ax88772_reset()`.
3. **Realtek RTL8152/RTL8153** (very common today; the 8153 is gigabit and runs at USB 2.0 speed):
   larger set-up, and some revisions want firmware patches. Reference: Linux
   `drivers/net/usb/r8152.c`.

Register sequences will be re-implemented from these, not copied, with the file and function named
in a comment beside each sequence.

## Hardware tests needed (to be run by a person with a Wii)

- **H1, enumeration** (code: `slippi_online/so_usbscan.c`, steps: [h1-usb-scan.md](h1-usb-scan.md)): a diagnostic build logs every `/dev/usb/ven` device (VID, PID, interface
  class/subclass, endpoints) to the SD log, with each adapter plugged in on its own and then
  together with a USB drive. Decides unknowns 1 and 2.
- **H2, raw timing:** the same build sends 1000 broadcast frames of 113 bytes through the first
  supported adapter and logs the time of each bulk-out call. A PC with Wireshark checks they
  arrive. Answers unknown 3 and is the first latency signal.
- **H3, receive:** a PC sends frames to the Wii's MAC at 60 per second for 10 minutes. The build
  logs gaps and errors. Answers unknown 4.

H1 is written (commit "kernel: test_usb_scan ..."); it adds no networking, only logging.

## Proposed order of work

1. This note. (done)
2. H1 diagnostic build. (done: H1c answered it)
3. The driver interface (proposed in [interface.md](interface.md); H2a, the first register reads,
   in [h2a-register-read.md](h2a-register-read.md)) and an AX88179 driver,
   plus the H2/H3 tests.
4. Netstack: ARP, IPv4, UDP, DHCP, DNS behind `so_socket.h`; PC unit tests in
   `slippi_online/tests/`.
5. TCP client behind `so_tcp.h`.
6. Path selection at start-up; full games through `tools/sweep/` against `main`.
7. More chips, one per change.
