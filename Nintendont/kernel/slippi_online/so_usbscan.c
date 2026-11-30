/* slippi_online/so_usbscan.c
 * Hardware test H1 (see so_usbscan.h). UNTESTED on a Wii.
 *
 * It asks /dev/usb/ven for its device list once, then of each device only
 * what usbstorage.c already asks of every device it looks at for a drive:
 * resume it (SUSPEND_RESUME) and read its descriptors (GETDEVPARAMS). It
 * sends nothing to any device, and it leaves IOS's own LAN adapter
 * (0b95:7720) alone, as usbstorage.c does. The request layouts follow
 * usbstorage.c (__has_device_after_change, USBStorage_UpdateRegisters_MainThread),
 * which follows libogc's usb.c.
 *
 * The kernel's code and data regions each have about 2 KB free (2026-11-30),
 * so this is kept small: the descriptors are logged as a hex dump of IOS's
 * answer, decoded on a PC (docs/driver-layer/h1-usb-scan.md).
 *
 * H1b: in H1 (2026-11-30, AX88179 alone) the list showed 0b95:1790, but
 * resume and GETDEVPARAMS both failed at once with -4. libogc's usb.c
 * (USB_Initialize) asks GETVERSION before anything else, and Nintendont's
 * usb.c doesn't; so this asks it first. Each step's result is logged
 * separately: descriptors before ATTACHFINISH without a resume, then
 * ATTACHFINISH, then resume and descriptors again, as H1 did. The buffers
 * are on the IOS heap, where usbstorage.c keeps its own.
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
#define LIST_TIMEOUT_MSG ((struct ipcmessage *)2)
#define DUMP_PER_LINE 48
#define USBV5_IOCTL_GETVERSION 0	/* libogc usb.c: should return 0x50001 */

/* What IOS reads and writes. Never freed: a list request that times out
 * stays pending and writes here later. Each member IOS reads or writes is
 * 32-byte aligned on its own: in H1 and H1b `in` followed the 16 bytes of
 * queue_slots and sat 16 bytes off, and IOS refused every request that read
 * it with -4 (IPC_EINVAL), for every device (H1b run 2, a USB drive too),
 * while the aligned outputs (the list, GETVERSION's answer) worked. */
#define IOS_ALIGNED __attribute__((aligned(32)))
typedef struct {
	usb_device_entry list[LIST_MAX] IOS_ALIGNED;
	u8 out[PARAMS_OUT] IOS_ALIGNED;	/* GETDEVPARAMS's answer; GETVERSION's first */
	struct ipcmessage msg IOS_ALIGNED;
	u32 queue_slots[4] IOS_ALIGNED;
	s32 in[8] IOS_ALIGNED;	/* SUSPEND_RESUME's and GETDEVPARAMS's input: the device id, then [2] */
} Io;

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

/* One device request as libogc's usb.c makes it (USBV5_SuspendResume,
 * USBV5_GetDescriptors): 32 bytes in, the device id first; [2] is "resume"
 * for SUSPEND_RESUME and the alternate setting (0) for GETDEVPARAMS. */
static s32 device_ioctl(s32 fd, Io *io, s32 id, s32 ioctl, s32 arg2)
{
	memset(io->in, 0, sizeof(io->in));
	io->in[0] = id;
	io->in[2] = arg2;
	if (ioctl != USBV5_IOCTL_GETDEVPARAMS)
		return IOS_Ioctl(fd, ioctl, io->in, sizeof(io->in), NULL, 0);
	memset(io->out, 0, sizeof(io->out));
	return IOS_Ioctl(fd, ioctl, io->in, sizeof(io->in), io->out, PARAMS_OUT);
}

void so_usbscan_log(void)
{
	struct ipcmessage *msg = NULL;
	Io *io;
	s32 fd, queue, timer, n, a, b;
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
	so_log("usbscan: H1c ven %d queue %d", (int)fd, (int)queue);
	if (fd < 0 || queue < 0)
		return;
	memset(io->out, 0, 32);
	a = IOS_Ioctl(fd, USBV5_IOCTL_GETVERSION, NULL, 0, io->out, 32);
	so_log("usbscan: version %d %08x", (int)a, (unsigned)*(u32 *)io->out);

	/* The first GETDEVICECHANGE on a handle is expected to answer at once
	 * (libogc relies on that); an IOS timer ends the wait in case it doesn't. */
	t0 = so_time_us();
	n = IOS_IoctlAsync(fd, USBV5_IOCTL_GETDEVICECHANGE, NULL, 0, io->list, sizeof(io->list), queue, &io->msg);
	timer = n < 0 ? -1 : TimerCreate(LIST_TIMEOUT_US, 0, queue, (int)LIST_TIMEOUT_MSG);
	if (timer < 0) {
		so_log("usbscan: list %d timer %d", (int)n, (int)timer);
		return;
	}
	mqueue_recv(queue, &msg, 0);
	TimerDestroy(timer);
	if (msg != &io->msg) {
		so_log("usbscan: no list after %u us", (unsigned)(so_time_us() - t0));
		return;
	}
	mqueue_ack(msg, 0);	/* as usbstorage.c's __ven_change_thread does */
	n = (s32)io->msg.result;
	so_log("usbscan: %d devices, %u us", (int)n, (unsigned)(so_time_us() - t0));
	if (n > LIST_MAX)
		n = LIST_MAX;

	/* Before ATTACHFINISH, no resume */
	for (i = 0; i < n; i++) {
		usb_device_entry *d = &io->list[i];
		if (d->vid == 0x0b95 && d->pid == 0x7720)
			continue;	/* IOS's own adapter: left alone */
		b = device_ioctl(fd, io, d->device_id, USBV5_IOCTL_GETDEVPARAMS, 0);
		so_log("usbscan: %d %04x:%04x id %08x token %08x, params %d", i, d->vid, d->pid,
			(unsigned)d->device_id, (unsigned)d->token, (int)b);
		if (b >= 0)
			dump(io->out);
	}

	/* what usbstorage.c and libogc do after each list */
	a = IOS_Ioctl(fd, USBV5_IOCTL_ATTACHFINISH, NULL, 0, NULL, 0);
	so_log("usbscan: attach finish %d", (int)a);

	/* After it, resume then descriptors, as usbstorage.c does */
	for (i = 0; i < n; i++) {
		usb_device_entry *d = &io->list[i];
		if (d->vid == 0x0b95 && d->pid == 0x7720) {
			so_log("usbscan: %d %04x:%04x IOS's adapter, left alone", i, d->vid, d->pid);
			continue;
		}
		a = device_ioctl(fd, io, d->device_id, USBV5_IOCTL_SUSPEND_RESUME, 1);
		b = device_ioctl(fd, io, d->device_id, USBV5_IOCTL_GETDEVPARAMS, 0);
		so_log("usbscan: %d %04x:%04x resume %d, params %d", i, d->vid, d->pid, (int)a, (int)b);
		if (b >= 0)
			dump(io->out);
	}
	so_log("usbscan: done");
}
