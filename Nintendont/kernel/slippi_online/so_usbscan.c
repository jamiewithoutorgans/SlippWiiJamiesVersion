/* slippi_online/so_usbscan.c
 * Hardware tests H1 and H2a (see so_usbscan.h). UNTESTED on a Wii.
 *
 * H1: it asks /dev/usb/ven for its version and device list once, then reads
 * each device's descriptors (GETDEVPARAMS), as usbstorage.c and libogc's
 * usb.c do. It leaves IOS's own LAN adapter (0b95:7720) alone, as
 * usbstorage.c does. The descriptors are logged as a hex dump of IOS's
 * answer, decoded on a PC (docs/driver-layer/h1-usb-scan.md): the kernel's
 * code and data regions each have about 2 KB free (2026-11-30).
 *
 * H2a (docs/driver-layer/h2a-register-read.md): of an ASIX AX88179
 * (0b95:1790) it then reads four registers, the first requests to the chip
 * itself. All are vendor control reads; nothing is written to the chip.
 *
 * What H1 found (2026-11-30): GETVERSION answers 0x50001; the descriptors
 * come back from the kernel once every buffer IOS reads is 32-byte aligned
 * (H1 and H1b's -4 was a misaligned input); SUSPEND_RESUME answers -4 even
 * then, and the descriptors don't need it, so it is no longer asked.
 */
#define SO_FILE_ID "usbscan"
#include "so_usbscan.h"
#include "so_platform.h"
#include "so_util.h"
#include "usb.h"
#include "usbstorage.h"
#include "ipc.h"
#include "syscalls.h"
#include "string.h"

#define LIST_MAX USB_MAX_DEVICES
#define PARAMS_OUT 0xC0		/* usbstorage.c GETDEVPARAMS_OUT_SIZE */
#define LIST_TIMEOUT_US 500000
#define CTRL_TIMEOUT_US 100000
#define TIMEOUT_MSG ((struct ipcmessage *)2)
#define TIMED_OUT -1000		/* ours: no answer before the timer (the request stays pending) */
#define DUMP_PER_LINE 48
#define USBV5_IOCTL_GETVERSION 0	/* libogc usb.c: should return 0x50001 */
#define USBV5_IOCTL_CTRLMSG 18		/* usb.c */

/* What IOS reads and writes. Never freed: a request that times out stays
 * pending and writes here later. Each member IOS reads or writes is 32-byte
 * aligned on its own: in H1 and H1b an input 16 bytes off a 32-byte boundary
 * made IOS refuse every request that read it with -4 (IPC_EINVAL). */
#define IOS_ALIGNED __attribute__((aligned(32)))
typedef struct {
	usb_device_entry list[LIST_MAX] IOS_ALIGNED;
	u8 out[PARAMS_OUT] IOS_ALIGNED;	/* GETDEVPARAMS's answer; GETVERSION's first */
	struct ipcmessage msg IOS_ALIGNED;
	u32 queue_slots[4] IOS_ALIGNED;
	s32 in[8] IOS_ALIGNED;		/* GETDEVPARAMS's input: the device id, then [2] the alternate setting */
	struct _usb_msg ctrl IOS_ALIGNED;	/* a control request (usb.c's layout) */
	u8 reg[32] IOS_ALIGNED;		/* its data */
} Io;

/* H2a's reads of an AX88179: vendor control reads, request = the register
 * space, value = the register (or the PHY's address), index = the byte count
 * (or the PHY register), as Linux's drivers/net/usb/ax88179_178a.c
 * (__ax88179_read_cmd) makes them. The chip answers little-endian. */
static const struct {
	char name[8];
	u8 request;
	u8 value;
	u8 index;
	u8 len;
} ax_reads[] = {
	{"usb", 0x01, 0x02, 1, 1},	/* PHYSICAL_LINK_STATUS: 0x02 high speed, 0x04 super speed (ax88179_link_reset) */
	{"status", 0x01, 0x03, 1, 1},	/* GENERAL_STATUS: 0x04 set on a UA2 chip, clear on a UA1 (ax88179_led_setting) */
	{"mac", 0x01, 0x10, 6, 6},	/* NODE_ID, the MAC address (ax88179_get_mac_addr); only its first 3 bytes logged */
	{"phy", 0x02, 0x03, 0x11, 2},	/* PHY 3's PHYSR: 0x0400 link, 0x4000 100M, 0x8000 1000M, 0x2000 full duplex (ax88179_link_reset) */
};

static void dump(const u8 *p)
{
	char line[2 * DUMP_PER_LINE + 1];
	int at, i;

	for (at = 0; at < PARAMS_OUT; at += DUMP_PER_LINE) {
		for (i = 0; i < DUMP_PER_LINE; i++)
			so_snprintf(line + 2 * i, 3, "%02x", p[at + i]);
		so_log("usbscan: %03x %s", at, line);
	}
}

/* Waits for the reply to an asynchronous request on `queue`, or for an IOS
 * timer. Returns its result, or TIMED_OUT (or < 0 without a timer). */
static s32 wait_reply(Io *io, s32 queue, u32 timeout_us)
{
	struct ipcmessage *msg = NULL, *late;
	s32 timer = TimerCreate((int)timeout_us, 0, queue, (int)TIMEOUT_MSG);
	if (timer < 0)
		return timer;	/* without a timer the wait could last for ever: don't wait */
	mqueue_recv(queue, &msg, 0);
	TimerDestroy(timer);
	if (msg != &io->msg)
		return TIMED_OUT;
	mqueue_ack(msg, 0);	/* as usbstorage.c's __ven_change_thread does */
	while (mqueue_recv(queue, &late, 1) >= 0)
		;	/* a timer that fired with the reply (as so_platform.c's so_event_wait drops it) */
	return (s32)io->msg.result;
}

/* A vendor control read, laid out as usb.c's __usb_control_message, but sent
 * asynchronously with a timer: usb.c's waits for ever, and a device that
 * never answered would hang the boot. */
static s32 ctrl_read(s32 fd, Io *io, s32 queue, s32 id, int which)
{
	struct _usb_msg *m = &io->ctrl;
	s32 res;

	memset(m, 0, sizeof(*m));
	memset(io->reg, 0, sizeof(io->reg));
	m->fd = id;
	m->ctrl.bmRequestType = USB_CTRLTYPE_DIR_DEVICE2HOST | USB_CTRLTYPE_TYPE_VENDOR | USB_CTRLTYPE_REC_DEVICE;
	m->ctrl.bmRequest = ax_reads[which].request;
	m->ctrl.wValue = ax_reads[which].value;
	m->ctrl.wIndex = ax_reads[which].index;
	m->ctrl.wLength = ax_reads[which].len;
	m->ctrl.rpData = io->reg;
	m->vec[0].data = m;
	m->vec[0].len = 64;
	m->vec[1].data = io->reg;
	m->vec[1].len = ax_reads[which].len;
	res = IOS_IoctlvAsync(fd, USBV5_IOCTL_CTRLMSG, 1, 1, m->vec, queue, &io->msg);
	return res < 0 ? res : wait_reply(io, queue, CTRL_TIMEOUT_US);
}

/* H2a: stops at the first request with no answer, which stays pending with
 * io->ctrl and io->msg. */
static void ax_probe(s32 fd, Io *io, s32 queue, s32 id)
{
	int i;
	for (i = 0; i < (int)(sizeof(ax_reads) / sizeof(ax_reads[0])); i++) {
		u64 t0 = so_time_us();
		s32 res = ctrl_read(fd, io, queue, id, i);
		so_log("usbscan: ax %s %d [%02x %02x %02x] %u us", ax_reads[i].name, (int)res, io->reg[0],
			io->reg[1], io->reg[2], (unsigned)(so_time_us() - t0));
		if (res == TIMED_OUT)
			return;
	}
}

void so_usbscan_log(void)
{
	Io *io;
	s32 fd, queue, n, a, b;
	u64 t0;
	int i;

	/* USB storage keeps a device list request of its own pending; a second
	 * one on the same handle is untried. */
	if (USBStorage_Started()) {
		so_log("usbscan: skipped, USB storage is on");
		return;
	}
	io = (Io *)heap_alloc_aligned(0, sizeof(Io), 32);	/* (not malloca: it shuts the Wii down when it fails) */
	fd = USB_Initialize();
	queue = io ? mqueue_create(io->queue_slots, 4) : -1;
	so_log("usbscan: H2a ven %d queue %d", (int)fd, (int)queue);
	if (fd < 0 || queue < 0)
		return;
	memset(io->out, 0, 32);
	a = IOS_Ioctl(fd, USBV5_IOCTL_GETVERSION, NULL, 0, io->out, 32);
	so_log("usbscan: version %d %08x", (int)a, (unsigned)*(u32 *)io->out);

	/* The first GETDEVICECHANGE on a handle answers at once (H1: in 64 to
	 * 101 us); the timer is there in case it doesn't. */
	t0 = so_time_us();
	n = IOS_IoctlAsync(fd, USBV5_IOCTL_GETDEVICECHANGE, NULL, 0, io->list, sizeof(io->list), queue, &io->msg);
	if (n >= 0)
		n = wait_reply(io, queue, LIST_TIMEOUT_US);
	so_log("usbscan: %d devices, %u us", (int)n, (unsigned)(so_time_us() - t0));
	if (n < 0)
		return;
	if (n > LIST_MAX)
		n = LIST_MAX;
	/* what usbstorage.c and libogc do after each list */
	a = IOS_Ioctl(fd, USBV5_IOCTL_ATTACHFINISH, NULL, 0, NULL, 0);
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
		b = IOS_Ioctl(fd, USBV5_IOCTL_GETDEVPARAMS, io->in, sizeof(io->in), io->out, PARAMS_OUT);
		so_log("usbscan: %d %04x:%04x id %08x, params %d", i, d->vid, d->pid, (unsigned)d->device_id, (int)b);
		if (b < 0)
			continue;
		dump(io->out);
		if (d->vid == 0x0b95 && d->pid == 0x1790)
			ax_probe(fd, io, queue, d->device_id);
	}
	so_log("usbscan: done");
}
