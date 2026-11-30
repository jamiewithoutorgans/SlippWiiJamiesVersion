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
 * back to back, timing each bulk transfer. The first test that writes to
 * the chip and sends anything.
 */
#define SO_FILE_ID "usbscan"
#include "so_usbscan.h"
#include "so_eth.h"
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

/* H2: set up, then 1000 frames, each timed. The log gets a summary, with
 * the times by bucket as so_socket.c's send_hist has them. */
static void h2_send(Io *io, s32 id)
{
	static const u32 bucket_us[5] = {500, 1000, 2000, 3000, 5000};
	SoEthDev dev;
	u32 sent = 0, errors = 0, min_us = 0xFFFFFFFF, max_us = 0, hist[6];
	u64 sum_us = 0, t0;
	s32 res, last_error = 0, first[3] = {0, 0, 0};
	u8 *frame = io->frame + so_eth_ax88179.tx_head;
	u32 n, i, us;
	int b;

	memset(&dev, 0, sizeof(dev));
	memset(hist, 0, sizeof(hist));
	so_eth_info(&dev.info, id, io->out);
	dev.drv = &so_eth_ax88179;
	if (!dev.drv->match(&dev.info)) {
		so_log("usbscan: H2 driver doesn't match (in %02x out %02x)", dev.info.ep_in, dev.info.ep_out);
		return;
	}
	t0 = so_time_us();
	res = dev.drv->start(&dev);
	so_log("usbscan: H2 start %d in %u ms: %u Mbit %s duplex, out %02x max %u, mac %02x:%02x:%02x", (int)res,
		(unsigned)((so_time_us() - t0) / 1000), dev.mbps, dev.full_duplex ? "full" : "half", dev.info.ep_out,
		dev.info.max_packet, dev.mac[0], dev.mac[1], dev.mac[2]);
	if (res < 0)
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
		res = so_eth_bulk(id, dev.info.ep_out, io->frame, n);
		us = (u32)(so_time_us() - t0);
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
		sum_us += us;
		min_us = us < min_us ? us : min_us;
		max_us = us > max_us ? us : max_us;
		for (b = 0; b < 5 && us >= bucket_us[b]; b++)
			;
		hist[b]++;
	}
	so_log("usbscan: H2 %u of %u frames (%u bytes) sent, %u errors (last %d), results %d %d %d", sent, H2_FRAMES, n,
		errors, (int)last_error, (int)first[0], (int)first[1], (int)first[2]);
	if (sent)
		so_log("usbscan: H2 us min %u avg %u max %u; under 0.5 1 2 3 5 ms, more: %u %u %u %u %u %u", min_us,
			(unsigned)(sum_us / sent), max_us, hist[0], hist[1], hist[2], hist[3], hist[4], hist[5]);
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
			if (test >= 2)
				h2_send(io, d->device_id);
		}
	}
	so_log("usbscan: done");
}
