/* slippi_online/so_eth.h
 * USB Ethernet adapters SlippWii drives itself, through the Wii's
 * /dev/usb/ven, for adapters IOS has no driver for (docs/driver-layer/
 * interface.md, approved 2026-11-30).
 *
 * This is the part hardware tests H2 and H3 need: a chip driver's set-up,
 * its send header, finding frames in what it receives, and the USB requests
 * drivers make. Link reports (link) come later.
 *
 * UNTESTED on a Wii.
 */
#ifndef SO_ETH_H
#define SO_ETH_H

#include "global.h"

/* What the scan learned of a device, from IOS's GETDEVPARAMS answer
 * (H1c: fields big-endian from IOS, descriptors from byte 20). */
typedef struct {
	s32 id;			/* /dev/usb/ven's device id */
	u16 vid, pid, bcd_device;
	u8 class, subclass, protocol;	/* of the interface */
	u8 ep_in, ep_out, ep_intr;	/* first bulk in, bulk out, interrupt in (0: none) */
	u16 max_packet;		/* of the bulk out endpoint; 512 at high speed (H1c) */
} SoEthInfo;

struct SoEthDriver;
typedef struct {
	SoEthInfo info;
	const struct SoEthDriver *drv;
	u8 mac[6];
	u16 mbps;		/* the link's speed, 0 while there is no link */
	u8 full_duplex;
} SoEthDev;

typedef struct SoEthDriver {
	const char *name;
	/* Does this driver take the device? */
	int (*match)(const SoEthInfo *info);
	/* Resets and sets up the chip, reads the MAC into dev->mac, waits up to a
	 * few seconds for a link. Start-up only: it sleeps, and is never on the
	 * packet path. Returns 0 with a link, 1 without one, < 0 on an error. */
	int (*start)(SoEthDev *dev);
	/* The bytes the chip wants in front of a frame (AX88179: 8). */
	u16 tx_head;
	/* Writes the chip's header into the tx_head bytes in front of `frame`
	 * (`len` bytes). In place, no copy. Returns the bytes to send from
	 * frame - tx_head, which must be 32-byte aligned. */
	u32 (*tx_wrap)(SoEthDev *dev, u8 *frame, u32 len);
	/* The largest bulk-in transfer the chip may send, as set up by start (a
	 * receive buffer must hold it: a shorter one would split a transfer). */
	u32 rx_size;
	/* The next frame in a received transfer (`buf`, `len` bytes): *pos starts
	 * at 0; returns 1 with *frame and *frame_len pointing into buf (no copy),
	 * 0 when there are no more. Frames the chip marked bad are skipped. */
	int (*rx_next)(SoEthDev *dev, const u8 *buf, u32 len, u32 *pos, const u8 **frame, u32 *frame_len);
} SoEthDriver;

extern const SoEthDriver so_eth_ax88179;
/* Tests (H3): sets the AX88179's bulk-in queue (ctrl, timer low, timer high,
 * size, inter-frame gap), which decides how long it holds received frames. */
s32 so_eth_ax88179_rx_queue(SoEthDev *dev, const u8 q[5]);

/* Fills `info` from a GETDEVPARAMS answer (`params`, PARAMS bytes). */
#define SO_ETH_PARAMS 0xC0
void so_eth_info(SoEthInfo *info, s32 id, const u8 *params);

/* ---- USB requests for drivers -------------------------------------------
 * Each is sent asynchronously and waited for with an IOS timer, since
 * Nintendont's usb.c waits for ever and a silent device would hang the Wii.
 * After a request that timed out (it stays pending, with the shared buffers)
 * every later one returns SO_ETH_TIMED_OUT at once. One thread at a time. */
#define SO_ETH_TIMED_OUT -1000
#define SO_ETH_STUCK -1001

/* Opens /dev/usb/ven (shared with usb.c) and the request buffers. Returns
 * the handle, or < 0. */
s32 so_eth_usb_open(void);
/* An ioctl on /dev/usb/ven, with the timeout. Buffers 32-byte aligned. */
s32 so_eth_usb_ioctl(s32 ioctl, void *in, u32 in_len, void *out, u32 out_len, u32 timeout_us);
/* A control request: `type` is bmRequestType (its top bit: device to host).
 * `data` (up to 64 bytes) needn't be aligned: it is copied. On success IOS
 * returns len + 8 (it counts the setup packet: H2a). */
s32 so_eth_ctrl(s32 id, u8 type, u8 request, u16 value, u16 index, void *data, u16 len);
/* A bulk transfer to or from `ep` (its top bit: in), waited for up to
 * `timeout_us`. `buf` must be 32-byte aligned. Returns IOS's result (the
 * bytes moved: H2). If it times out, the transfer is cancelled; if the
 * cancel brings its answer back, later requests can still be made (H3
 * logs whether it does). */
s32 so_eth_bulk(s32 id, u8 ep, void *buf, u32 len, u32 timeout_us);

#endif
