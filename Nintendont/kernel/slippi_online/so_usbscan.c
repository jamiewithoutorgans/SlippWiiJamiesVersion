/* slippi_online/so_usbscan.c
 * Hardware tests H1, H2a and H2 (see so_usbscan.h). UNTESTED on a Wii.
 *
 * H1 (test_usb_scan=1): it asks /dev/usb/ven for its version and device list
 * once, then reads each device's descriptors (GETDEVPARAMS), as usbstorage.c
 * and libogc's usb.c do, and logs them as a hex dump, decoded on a PC
 * (docs/driver-layer/h1-usb-scan.md). It leaves IOS's own LAN adapter
 * (0b95:7720) alone, as usbstorage.c does.
 *
 * H2a (test_usb_scan=1, docs/driver-layer/h2a-register-read.md): of an ASIX
 * AX88179 (0b95:1790) it reads four registers. Nothing is written.
 *
 * H2 (test_usb_scan=2, docs/driver-layer/h2-send.md): it then sets the
 * AX88179 up (so_eth_ax88179.c) and sends 1000 numbered broadcast frames
 * back to back, timing each bulk transfer.
 *
 * H3 (test_usb_scan=3, docs/driver-layer/h3-echo.md): it sets the AX88179
 * up and, for a minute, sends back every test frame a PC sends it
 * (tools/usbnet/h3_echo.py), under four bulk-in queue settings in turn; the
 * PC measures the round trips. H3b: in H3 (2026-11-30) no bulk-in transfer
 * ever completed (26 KB requested, into the online heap); now 16 KB, into
 * the IOS heap, and the receive registers are read back first.
 */
#define SO_FILE_ID "usbscan"
#include "so_usbscan.h"
#include "so_eth.h"
#include "so_alloc.h"
#include "so_platform.h"
#include "so_util.h"
#include "usb.h"
#include "usbstorage.h"
#include "syscalls.h"
#include "string.h"

#define LIST_MAX USB_MAX_DEVICES
#define LIST_TIMEOUT_US 500000
#define DUMP_PER_LINE 48
#define USBV5_IOCTL_GETVERSION 0	/* libogc usb.c: should return 0x50001 */
#define H2_FRAMES 1000
#define H2_FRAME_LEN 155		/* a pad datagram's frame: 113 bytes of UDP payload + 42 of headers */
#define H2_ETHERTYPE 0x88b5		/* IEEE 802 "local experimental" */
#define H3_SETTLE_US 1000000		/* H2: the first 0.39 s after the link came up were lost */
#define H3_VARIANT_US 10000000
#define H3_FIRST_WAIT_US 10000000	/* for the PC's first frame */
#define H3_WAIT_US 2000000		/* then (the PC sends 60 a second) */

/* What IOS reads and writes, each member 32-byte aligned on its own (H1). */
#define IOS_ALIGNED __attribute__((aligned(32)))
typedef struct {
	usb_device_entry list[LIST_MAX] IOS_ALIGNED;
	u8 out[SO_ETH_PARAMS] IOS_ALIGNED;	/* GETDEVPARAMS's answer; GETVERSION's first */
	s32 in[8] IOS_ALIGNED;		/* GETDEVPARAMS's input: the device id, then [2] the alternate setting */
	u8 frame[256] IOS_ALIGNED;	/* H2's transfer: the chip's header, then the frame */
} Io;

/* H2a's reads of an AX88179, as Linux's ax88179_178a.c makes them (see
 * so_eth_ax88179.c): request = the register space, value = the register (or
 * the PHY's address), index = the byte count (or the PHY register). */
static const struct {
	char name[8];
	u8 request;
	u8 value;
	u8 index;
	u8 len;
} ax_reads[] = {
	{"usb", 0x01, 0x02, 1, 1},	/* PHYSICAL_LINK_STATUS: 0x02 high speed (ax88179_link_reset) */
	{"status", 0x01, 0x03, 1, 1},	/* GENERAL_STATUS: 0x04 set on a UA2 chip (ax88179_led_setting) */
	{"mac", 0x01, 0x10, 6, 6},	/* NODE_ID (ax88179_get_mac_addr); only its first 3 bytes logged */
	{"phy", 0x02, 0x03, 0x11, 2},	/* PHY 3's PHYSR, little-endian: 0x0400 link (ax88179_link_reset) */
};

static void dump(const u8 *p)
{
	char line[2 * DUMP_PER_LINE + 1];
	int at, i;

	for (at = 0; at < SO_ETH_PARAMS; at += DUMP_PER_LINE) {
		for (i = 0; i < DUMP_PER_LINE; i++)
			so_snprintf(line + 2 * i, 3, "%02x", p[at + i]);
		so_log("usbscan: %03x %s", at, line);
	}
}

/* H2a. Returns < 0 if a request got no answer (no more can be made). */
static int ax_probe(s32 id)
{
	u8 reg[8];
	int i;
	for (i = 0; i < (int)(sizeof(ax_reads) / sizeof(ax_reads[0])); i++) {
		u64 t0 = so_time_us();
		s32 res;
		memset(reg, 0, sizeof(reg));
		res = so_eth_ctrl(id, USB_CTRLTYPE_DIR_DEVICE2HOST | USB_CTRLTYPE_TYPE_VENDOR | USB_CTRLTYPE_REC_DEVICE,
			ax_reads[i].request, ax_reads[i].value, ax_reads[i].index, reg, ax_reads[i].len);
		so_log("usbscan: ax %s %d [%02x %02x %02x] %u us", ax_reads[i].name, (int)res, reg[0], reg[1], reg[2],
			(unsigned)(so_time_us() - t0));
		if (res == SO_ETH_TIMED_OUT || res == SO_ETH_STUCK)
			return -1;
	}
	return 0;
}

/* Times by bucket, as so_socket.c's send_hist has them */
typedef struct {
	u32 count, min_us, max_us, hist[6];
	u64 sum_us;
} Times;

static void time_add(Times *t, u32 us)
{
	static const u32 bucket_us[5] = {500, 1000, 2000, 3000, 5000};
	int b;
	if (!t->count || us < t->min_us)
		t->min_us = us;
	if (us > t->max_us)
		t->max_us = us;
	t->count++;
	t->sum_us += us;
	for (b = 0; b < 5 && us >= bucket_us[b]; b++)
		;
	t->hist[b]++;
}

static void time_log(const char *what, const Times *t)
{
	if (t->count)
		so_log("usbscan: %s us min %u avg %u max %u; under 0.5 1 2 3 5 ms, more: %u %u %u %u %u %u", what,
			t->min_us, (unsigned)(t->sum_us / t->count), t->max_us, t->hist[0], t->hist[1], t->hist[2],
			t->hist[3], t->hist[4], t->hist[5]);
}

/* Sets the AX88179 up (H2, H3). Returns start's result, or -1. */
static int setup(Io *io, s32 id, SoEthDev *dev)
{
	u64 t0;
	int res;
	memset(dev, 0, sizeof(*dev));
	so_eth_info(&dev->info, id, io->out);
	dev->drv = &so_eth_ax88179;
	if (!dev->drv->match(&dev->info)) {
		so_log("usbscan: driver doesn't match (in %02x out %02x)", dev->info.ep_in, dev->info.ep_out);
		return -1;
	}
	t0 = so_time_us();
	res = dev->drv->start(dev);
	so_log("usbscan: start %d in %u ms: %u Mbit %s duplex, in %02x out %02x max %u, mac %02x:%02x:%02x", res,
		(unsigned)((so_time_us() - t0) / 1000), dev->mbps, dev->full_duplex ? "full" : "half", dev->info.ep_in,
		dev->info.ep_out, dev->info.max_packet, dev->mac[0], dev->mac[1], dev->mac[2]);
	return res;
}

/* H2: 1000 frames back to back, each timed. */
static void h2_send(Io *io, s32 id)
{
	SoEthDev dev;
	Times t;
	u32 sent = 0, errors = 0;
	u64 t0;
	s32 res, last_error = 0, first[3] = {0, 0, 0};
	u8 *frame = io->frame + so_eth_ax88179.tx_head;
	u32 n = 0, i;

	memset(&t, 0, sizeof(t));
	if (setup(io, id, &dev) < 0)
		return;

	/* Broadcast, from our MAC, IEEE's local experimental type, "SLPWII H2 ",
	 * then the frame's number (big-endian), then zeros */
	memset(io->frame, 0, sizeof(io->frame));
	memset(frame, 0xff, 6);
	memcpy(frame + 6, dev.mac, 6);
	frame[12] = (u8)(H2_ETHERTYPE >> 8);
	frame[13] = (u8)H2_ETHERTYPE;
	memcpy(frame + 14, "SLPWII H2 ", 10);
	for (i = 0; i < H2_FRAMES; i++) {
		frame[24] = (u8)(i >> 24);
		frame[25] = (u8)(i >> 16);
		frame[26] = (u8)(i >> 8);
		frame[27] = (u8)i;
		n = dev.drv->tx_wrap(&dev, frame, H2_FRAME_LEN);
		t0 = so_time_us();
		res = so_eth_bulk(id, dev.info.ep_out, io->frame, n, 100000);
		if (i < 3)
			first[i] = res;
		if (res < 0) {
			errors++;
			last_error = res;
			if (res == SO_ETH_TIMED_OUT || res == SO_ETH_STUCK)
				break;
			continue;
		}
		sent++;
		time_add(&t, (u32)(so_time_us() - t0));
	}
	so_log("usbscan: H2 %u of %u frames (%u bytes) sent, %u errors (last %d), results %d %d %d", sent, H2_FRAMES, n,
		errors, (int)last_error, (int)first[0], (int)first[1], (int)first[2]);
	time_log("H2", &t);
}

/* H3's bulk-in queue settings, 10 s each: the chip holds received frames
 * back until a transfer fills or its timer runs out (ax88179_link_reset).
 * Linux's, with the size capped at 0x0e (16 KB) as so_eth_ax88179.c caps it.
 * E is C again, receiving into the online heap instead of the IOS heap. */
static const u8 h3_queues[5][5] = {
	{7, 0x20, 3, 0x0e, 0xff},	/* A: Linux's for a 1000 Mbit link at high speed (AX88179_BULKIN_SIZE[1]) */
	{7, 0x4f, 0, 0x0e, 0xff},	/* B: Linux's at start-up ([0]) */
	{7, 0, 0, 0x0e, 0xff},		/* C: B with the timer 0 */
	{0, 0, 0, 0x0e, 0xff},		/* D: C with the control byte 0 */
	{7, 0, 0, 0x0e, 0xff},		/* E: C, into the online heap */
};

/* H3: sends back each "SLPWII H3 " frame (from tools/usbnet/h3_echo.py) to
 * its sender, as "SLPWII H3R", with the variant's letter in byte 28 and the
 * number of frames in its transfer in byte 29. */
static void h3_echo(Io *io, s32 id)
{
	SoEthDev dev;
	/* 16 KB each: on the IOS heap, where usbstorage.c's bulk reads go, and on the online heap (E) */
	u8 *rx_ios = (u8 *)heap_alloc_aligned(0, so_eth_ax88179.rx_size, 32);
	u8 *rx_arena = (u8 *)so_malloc(so_eth_ax88179.rx_size);
	u8 *rx = rx_ios;
	u8 *reply = io->frame + so_eth_ax88179.tx_head;
	u8 regs[4];
	u32 total = 0;
	int v;

	if (!rx_ios || setup(io, id, &dev) != 0) {
		so_log("usbscan: H3 not run (IOS heap buffer %d, no link?)", rx_ios != NULL);
		return;
	}
	/* RX_CTL and MEDIUM_STATUS_MODE as the chip has them (little-endian) */
	memset(regs, 0, sizeof(regs));
	so_log("usbscan: H3 rx_ctl %d [%02x %02x], medium %d [%02x %02x], buffers %08x %08x",
		(int)so_eth_ctrl(id, USB_CTRLTYPE_DIR_DEVICE2HOST | USB_CTRLTYPE_TYPE_VENDOR, 0x01, 0x0b, 2, regs, 2),
		regs[0], regs[1],
		(int)so_eth_ctrl(id, USB_CTRLTYPE_DIR_DEVICE2HOST | USB_CTRLTYPE_TYPE_VENDOR, 0x01, 0x22, 2, regs + 2, 2),
		regs[2], regs[3], (unsigned)(u32)rx_ios, (unsigned)(u32)rx_arena);
	so_sleep_us(H3_SETTLE_US);
	for (v = 0; v < 5; v++) {
		Times send, turn;
		u32 transfers = 0, frames = 0, echoed = 0, other = 0, errors = 0, timeouts = 0, per[4] = {0, 0, 0, 0};
		u64 end;
		s32 res;
		if (v == 4) {
			if (!total || !rx_arena)
				break;	/* nothing came with the IOS heap's buffer, or no online heap's: E tells nothing */
			rx = rx_arena;
		}
		res = so_eth_ax88179_rx_queue(&dev, h3_queues[v]);
		so_log("usbscan: H3 %c queue %02x %02x %02x %02x %02x: %d", 'A' + v, h3_queues[v][0], h3_queues[v][1],
			h3_queues[v][2], h3_queues[v][3], h3_queues[v][4], (int)res);
		memset(&send, 0, sizeof(send));
		memset(&turn, 0, sizeof(turn));
		end = so_time_us() + H3_VARIANT_US;
		while (res >= 0 && so_time_us() < end) {
			const u8 *f;
			u32 flen, pos = 0, nf = 0;
			u64 t_in;
			res = so_eth_bulk(id, dev.info.ep_in, rx, so_eth_ax88179.rx_size,
				transfers ? H3_WAIT_US : H3_FIRST_WAIT_US);
			if (res == SO_ETH_TIMED_OUT) {
				timeouts++;
				res = so_eth_usb_ioctl(0, NULL, 0, io->out, 32, 100000);	/* GETVERSION: are requests still possible? */
				continue;
			}
			if (res < 0) {
				errors++;
				res = 0;
				continue;
			}
			t_in = so_time_us();
			transfers++;
			while (dev.drv->rx_next(&dev, rx, (u32)res, &pos, &f, &flen)) {
				u64 t0;
				nf++;
				if (flen < 30 || f[12] != (u8)(H2_ETHERTYPE >> 8) || f[13] != (u8)H2_ETHERTYPE ||
				    memcmp(f + 14, "SLPWII H3 ", 10) != 0) {
					other++;
					continue;
				}
				if (flen > H2_FRAME_LEN)
					flen = H2_FRAME_LEN;
				memcpy(reply, f + 6, 6);	/* back to its sender */
				memcpy(reply + 6, dev.mac, 6);
				memcpy(reply + 12, f + 12, flen - 12);
				reply[23] = 'R';
				reply[28] = (u8)('A' + v);
				reply[29] = (u8)nf;
				t0 = so_time_us();
				if (so_eth_bulk(id, dev.info.ep_out, io->frame, dev.drv->tx_wrap(&dev, reply, flen), 100000) < 0) {
					errors++;
					continue;
				}
				time_add(&send, (u32)(so_time_us() - t0));
				time_add(&turn, (u32)(so_time_us() - t_in));
				echoed++;
			}
			frames += nf;
			total += nf;
			per[nf < 4 ? (nf ? nf - 1 : 0) : 3]++;
		}
		so_log("usbscan: H3 %c: %u transfers, %u frames (1 %u, 2 %u, 3 %u, 4+ %u a transfer), %u echoed, %u other, "
			"%u errors, %u timeouts", 'A' + v, transfers, frames, per[0], per[1], per[2], per[3], echoed, other,
			errors, timeouts);
		{
			char what[16];
			so_snprintf(what, sizeof(what), "H3 %c send", 'A' + v);
			time_log(what, &send);
			so_snprintf(what, sizeof(what), "H3 %c turn", 'A' + v);
			time_log(what, &turn);
		}
		if (res < 0) {
			so_log("usbscan: H3 stopped (%d)", (int)res);
			break;
		}
	}
}

void so_usbscan_log(int test)
{
	Io *io;
	s32 fd, n, a, b;
	u64 t0;
	int i;

	/* USB storage keeps a device list request of its own pending; a second
	 * one on the same handle is untried. */
	if (USBStorage_Started()) {
		so_log("usbscan: skipped, USB storage is on");
		return;
	}
	io = (Io *)heap_alloc_aligned(0, sizeof(Io), 32);	/* (not malloca: it shuts the Wii down when it fails) */
	fd = io ? so_eth_usb_open() : -1;
	so_log("usbscan: H2 build, test %d, ven %d", test, (int)fd);
	if (fd < 0)
		return;
	memset(io->out, 0, 32);
	a = so_eth_usb_ioctl(USBV5_IOCTL_GETVERSION, NULL, 0, io->out, 32, LIST_TIMEOUT_US);
	so_log("usbscan: version %d %08x", (int)a, (unsigned)*(u32 *)io->out);

	/* The first GETDEVICECHANGE on a handle answers at once (H1: 64 to 101 us) */
	t0 = so_time_us();
	n = so_eth_usb_ioctl(USBV5_IOCTL_GETDEVICECHANGE, NULL, 0, io->list, sizeof(io->list), LIST_TIMEOUT_US);
	so_log("usbscan: %d devices, %u us", (int)n, (unsigned)(so_time_us() - t0));
	if (n < 0)
		return;
	if (n > LIST_MAX)
		n = LIST_MAX;
	/* what usbstorage.c and libogc do after each list */
	a = so_eth_usb_ioctl(USBV5_IOCTL_ATTACHFINISH, NULL, 0, NULL, 0, LIST_TIMEOUT_US);
	so_log("usbscan: attach finish %d", (int)a);

	for (i = 0; i < n; i++) {
		usb_device_entry *d = &io->list[i];
		if (d->vid == 0x0b95 && d->pid == 0x7720) {
			so_log("usbscan: %d %04x:%04x IOS's adapter, left alone", i, d->vid, d->pid);
			continue;
		}
		memset(io->in, 0, sizeof(io->in));
		io->in[0] = d->device_id;
		memset(io->out, 0, sizeof(io->out));
		b = so_eth_usb_ioctl(USBV5_IOCTL_GETDEVPARAMS, io->in, sizeof(io->in), io->out, SO_ETH_PARAMS, LIST_TIMEOUT_US);
		so_log("usbscan: %d %04x:%04x id %08x, params %d", i, d->vid, d->pid, (unsigned)d->device_id, (int)b);
		if (b < 0)
			continue;
		dump(io->out);
		if (d->vid == 0x0b95 && d->pid == 0x1790) {
			if (ax_probe(d->device_id) < 0)
				break;
			if (test == 2)
				h2_send(io, d->device_id);
			else if (test == 3)
				h3_echo(io, d->device_id);
		}
	}
	so_log("usbscan: done");
}
