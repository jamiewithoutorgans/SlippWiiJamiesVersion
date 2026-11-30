# The USB Ethernet driver interface: a proposal

*Status: approved 2026-11-30 (path choice as written; no changes asked). No code yet. Everything about the Wii's behaviour in it
is UNTESTED unless it names a hardware result.*

## What it is for

On a Wii whose LAN adapter IOS has no driver for (the AX88179 first), SlippWii talks to the adapter
itself through `/dev/usb/ven`, under a small IP stack of its own, and offers the same functions the
client uses today (`so_socket.h`, `so_tcp.h`, `so_resolve()`, `so_local_ip()`). ENet, TLS, the
WebSocket, STUN, matchmaking and netplay don't change. See [feasibility.md](feasibility.md) for why.

This page proposes the piece at the bottom: what a chip driver provides, and how packets move
through it. The IP stack above it gets its own page later.

## Which path, IOS's or ours

Decided once, at start-up, before the socket opens:

- **Ours** when `/dev/usb/ven` lists a device one of our drivers matches.
- **IOS's** otherwise, exactly as today. IOS's own adapter (`0b95:7720`) is never in our driver table,
  so the RVL-015 and the A1277 keep IOS's path and nothing about them changes.
- With both kinds plugged in: IOS's path (the one that is known to work).

No setting, no menu: the adapter that is plugged in decides. The log says which path was taken, so
a player's problem report shows it.

## A chip driver

```c
/* What the scan learned of a device (H1: from GETDEVPARAMS, fields big-endian from IOS). */
typedef struct {
	s32 id;			/* /dev/usb/ven's device id */
	u16 vid, pid, bcd_device;
	u8 class, subclass, protocol;	/* of the interface */
	u8 ep_in, ep_out, ep_intr;	/* bulk in, bulk out, interrupt in (0: none) */
	u16 max_packet;		/* bulk; 512 at high speed (H1c) */
} SoEthInfo;

typedef struct SoEthDev SoEthDev;	/* one per adapter: SoEthInfo, the MAC, the driver's state */

typedef struct {
	const char *name;
	/* Does this driver take the device? (VID/PID, or class for CDC) */
	int (*match)(const SoEthInfo *info);
	/* Resets and sets up the chip, reads the MAC. Control requests, may take
	 * milliseconds: called once at start-up, never on the packet path.
	 * Returns 0 or < 0. */
	int (*start)(SoEthDev *dev, u8 mac[6]);
	/* The bytes the chip wants in front of a frame (AX88179: 8), written by
	 * tx_wrap into room the caller left; and after it (none so far). */
	u16 tx_head, tx_tail;
	/* Writes the chip's header in front of a frame of `len` bytes at `frame`.
	 * In place: no copy. Returns the bytes to send, header included. */
	u32 (*tx_wrap)(SoEthDev *dev, u8 *frame, u32 len);
	/* The size of one bulk-in transfer, and the next frame in a received
	 * transfer: *pos starts at 0; returns 1 with *frame and *len pointing
	 * into buf (no copy), 0 when there are no more. Frames the chip marked
	 * bad are skipped and counted. */
	u32 rx_size;
	int (*rx_next)(SoEthDev *dev, const u8 *buf, u32 len, u32 *pos, const u8 **frame, u32 *frame_len);
	/* Link up (1) or down (0), and the speed, from an interrupt-endpoint
	 * report or a register read. */
	int (*link)(SoEthDev *dev, u32 *mbps);
} SoEthDriver;
```

Drivers live in `slippi_online/so_eth_<chip>.c`, one per chip, each with a comment naming the Linux
file and function every register sequence came from. A table lists them; `match` picks one.

## How a packet moves

### Sending (the sender thread, which exists today)

Today `so_socket_send` copies the datagram into a `TxSlot`, and the sender thread hands it to IOS's
`sendto`. On our path the copy stays the one copy, and the slot gets room in front:

```
TxSlot.data:  [chip header (tx_head)] [Ethernet 14] [IPv4 20] [UDP 8] [payload ...]
              ^ 32-byte aligned: the bulk-out buffer starts here
```

- `so_socket_send` copies the payload to its fixed offset (`tx_head` + 42), as it copies it to offset
  0 today.
- The sender thread writes the UDP, IPv4 and Ethernet headers in front of it (the destination MAC
  from a small ARP table), then calls `tx_wrap`, then one bulk-out transfer of the whole slot.
- The bulk-out buffer must start 32-byte aligned (H1: IOS refuses a misaligned buffer with -4;
  Nintendont's `usb.c` checks it too), so the slot's start is the chip header's start, and the
  payload's offset is whatever follows the headers.
- The sender thread already exists so that callers never wait on IOS: they still don't.

### Receiving (a receive thread, as today)

Today a thread stays blocked in IOS's `recvfrom` and queues each datagram in the `RxSlot` ring. On
our path a thread stays blocked in a bulk-in transfer instead:

1. Bulk-in into one preallocated buffer of `rx_size` bytes.
2. `rx_next` walks the frames in it, in place.
3. Each frame: Ethernet type, then ARP (answered from the receive thread: a reply is one more
   bulk-out) or IPv4 → UDP to our port → copied into the `RxSlot` ring (the one copy), the wake event
   signalled, as today. TCP segments go to the TCP client.
4. Back to 1.

No sleeps and no polling: the thread is blocked in IOS until the chip hands over a transfer. It
needs a stack; the stack region is full (its stacks add up to its 0xF000 bytes), but on our path
IOS's receive thread isn't started, so ours takes its 4 KB stack. (`so_socket.c`'s spare sender
already runs on a stack from the online heap; that is the fallback.)

**The chip can hold frames back.** The AX88179 bundles received frames into one transfer and waits
to fill it, up to a timer and a size it is given (`AX_RX_BULKIN_QCTRL`; Linux's setting for 100 Mbit
at high speed is timer 0x07ae, size 0x18, from `AX88179_BULKIN_SIZE[2]` in `ax88179_link_reset()`;
the timer's unit isn't documented there). That wait is latency. H3 measures it on the Wii and we
pick the smallest setting that still works. This matters more than anything else on this page.

### Link status

The interrupt endpoint (0x81, every 128 ms: H1c) reports link changes. A low-priority thread reads
it; a lost link is logged and reported to the client the way a lost connection is today. Not on the
packet path.

## Buffers

All taken once, from the online heap (512 KB, peak use 267 KB in the H1 runs), when our path starts:

| What | Size | Note |
|---|---|---|
| `TxSlot` ring | as today, plus 64 bytes of headroom per slot | 16 slots |
| `RxSlot` ring | as today | 32 slots |
| bulk-in buffer | `rx_size` (AX88179: chosen in H3, about 4 KB) | one |
| interrupt buffer | 32 bytes | one |
| ARP table | 8 entries | gateway, opponents |
| TCP | a few KB | matchmaking only |

Every buffer IOS reads or writes starts 32-byte aligned on its own (H1's lesson).

## The AX88179's details (from Linux, to be checked on the Wii)

From `drivers/net/usb/ax88179_178a.c`:

- **Sending** (`ax88179_tx_fixup()`): an 8-byte header, two little-endian words: the frame's length;
  then 0, or `0x80008000` when length + 8 is a multiple of the bulk packet size (512), which asks the
  chip to pad.
- **Receiving** (`ax88179_rx_fixup()`): the transfer ends with a 4-byte word: the number of
  per-frame headers (low 16 bits) and where they start (high 16 bits). Each header is a
  little-endian word: the frame's length in bits 16-28, bit 29 a CRC error, bit 31 dropped. A
  header of length 0 is a dummy, skipped. Each frame starts with 2 bytes of padding and is padded to
  8 bytes.
- **Set-up** (`ax88179_reset()`, `ax88179_link_reset()`): power the PHY, select clocks, read the MAC,
  set the bulk-in timer and size, set receive filtering (our MAC, broadcast), and, once the PHY has
  link, the medium mode (100 Mbit, full duplex). The exact sequence goes in the driver, with each step's
  Linux function beside it.
- **Endpoints**: Linux uses 0x81, 0x82 and 0x03. This adapter has a fourth (0x05, bulk out) and three
  configurations (H1c), which suggests an AX88179A; upstream Linux treats it as an AX88179.

## Order of work

1. This proposal. (approved)
2. H2a (written): the first register reads, timing one control request.
3. `so_eth.h` and the AX88179 driver's `start` (set-up only), with H2: the chip set up, a broadcast
   frame sent 1000 times, each bulk-out timed, checked with Wireshark on a PC.
4. H3: receiving, and the bulk-in timer's effect on latency.
5. The IP stack (ARP, IPv4, UDP, DHCP, DNS), with PC unit tests in `slippi_online/tests/`.
6. The TCP client.
7. Path selection, then full games through `tools/sweep/` against `main`, measured.

## Memory budget

The kernel's regions are fixed (`Nintendont/kernel/kernel.ld`), and the memory around them is taken:
the online heap at 0x12E00000, the disc read buffer at 0x12E80000, the stack region full. Room for this
work comes from inside the kernel. Measured with arm-none-eabi-gcc 13.2 (devkitARM lays out a little
differently; the build fails with `region ... overflowed by N bytes` if it doesn't fit):

| Build | Code region free | Data region free |
|---|---|---|
| `main` (64063d0) | 2088 | 2284 |
| with H2a (2ccbc51) | 784 | 1900 |
| Triforce support removed (2dbcfc2) | 10512 | 2668 |

The driver and the IP stack are estimated at 12 to 18 KB of code, so this isn't enough for all of it.
When the free space nears the limit we revisit; the next candidates are building `so_selftest.c`
(about 7 KB) only into test builds, and `-Os` for cold kernel files (only with measurements).
Read-only tables of the new code can also go into the code region, as `so_tls.c`'s do.

## Decisions

- 2026-11-30: the plugged-in adapter decides; IOS's path when both kinds are plugged in. Approved.
- 2026-11-30: no changes to the proposal before code starts.
- 2026-11-30: make room by removing Triforce arcade support (dead code in SlippWii); revisit
  when the space nears the limit.
