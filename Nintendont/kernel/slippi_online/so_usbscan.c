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
 * so this is kept small: the buffers are on the online heap, and the
 * descriptors are logged as a hex dump of IOS's answer, decoded on a PC
 * (docs/driver-layer/h1-usb-scan.md), rather than decoded here.
 */
#define SO_FILE_ID "usbscan"
#include "so_usbscan.h"
#include "so_alloc.h"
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

/* What IOS reads and writes, 32-byte aligned as so_malloc gives it. Never
 * freed: a list request that times out stays pending and writes here later. */
typedef struct {
	usb_device_entry list[LIST_MAX];
	u8 params_out[PARAMS_OUT];
	struct ipcmessage msg;
	u32 queue_slots[4];
	s32 resume_in[8];
	u32 params_in[8];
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

void so_usbscan_log(void)
{
	struct ipcmessage *msg = NULL;
	Io *io;
	s32 fd, queue, timer, n, a, b;
	u64 t0, t1, t2;
	int i;

	/* USB storage keeps a device list request of its own pending; a second
	 * one on the same handle is untried. */
	if (USBStorage_Started()) {
		so_log("usbscan: skipped, USB storage is on");
		return;
	}
	io = (Io *)so_malloc(sizeof(Io));
	fd = USB_Initialize();
	queue = io ? mqueue_create(io->queue_slots, 4) : -1;
	so_log("usbscan: ven %d queue %d", (int)fd, (int)queue);
	if (fd < 0 || queue < 0)
		return;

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
	/* what usbstorage.c does after each list (USBStorage_UpdateRegisters_MainThread) */
	IOS_Ioctl(fd, USBV5_IOCTL_ATTACHFINISH, NULL, 0, NULL, 0);
	so_log("usbscan: %d devices, %u us", (int)n, (unsigned)(so_time_us() - t0));

	for (i = 0; i < n && i < LIST_MAX; i++) {
		usb_device_entry *d = &io->list[i];
		if (d->vid == 0x0b95 && d->pid == 0x7720) {
			so_log("usbscan: %d %04x:%04x IOS's adapter, left alone", i, d->vid, d->pid);
			continue;
		}
		memset(io->resume_in, 0, sizeof(io->resume_in));
		io->resume_in[0] = d->device_id;
		io->resume_in[2] = 1;
		memset(io->params_in, 0, sizeof(io->params_in));
		io->params_in[0] = (u32)d->device_id;	/* [2] = 0: alternate setting 0 */
		memset(io->params_out, 0, sizeof(io->params_out));
		t0 = so_time_us();
		a = IOS_Ioctl(fd, USBV5_IOCTL_SUSPEND_RESUME, io->resume_in, sizeof(io->resume_in), NULL, 0);
		t1 = so_time_us();
		b = IOS_Ioctl(fd, USBV5_IOCTL_GETDEVPARAMS, io->params_in, sizeof(io->params_in), io->params_out, PARAMS_OUT);
		t2 = so_time_us();
		so_log("usbscan: %d %04x:%04x id %08x resume %d %u us, params %d %u us", i, d->vid, d->pid,
			(unsigned)d->device_id, (int)a, (unsigned)(t1 - t0), (int)b, (unsigned)(t2 - t1));
		if (b >= 0)
			dump(io->params_out);
	}
	so_log("usbscan: done");
}
