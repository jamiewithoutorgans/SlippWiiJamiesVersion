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
 * Multi-byte descriptor fields are logged as raw bytes, in the order IOS
 * gives them: whether IOS swaps them to big-endian is one of the things this
 * test is for (a VID of 0b95 reads "95 0b" if it does not). The whole buffer
 * is dumped in hex as well, so the walk below can be checked against it.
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
#define DESC_OFFSET 20		/* usbstorage.c GETDEVPARAMS_DESC_OFFSET */
#define LIST_TIMEOUT_US 500000
#define LIST_TIMEOUT_MSG ((struct ipcmessage *)2)
#define DUMP_PER_LINE 48

/* What IOS reads and writes: static, since a list request that times out
 * stays pending and writes here later; 32-byte aligned, as IOS needs. */
static usb_device_entry list[LIST_MAX] __attribute__((aligned(32)));
static struct ipcmessage list_msg __attribute__((aligned(32)));
static u32 queue_slots[4] __attribute__((aligned(32)));
static s32 resume_in[8] __attribute__((aligned(32)));
static u32 params_in[8] __attribute__((aligned(32)));
static u8 params_out[PARAMS_OUT] __attribute__((aligned(32)));

/* The device list: the first GETDEVICECHANGE on a handle is expected to
 * answer at once (libogc relies on that); in case it doesn't, an IOS timer
 * ends the wait. Returns the number of devices, or < 0. */
static int get_list(s32 fd)
{
	struct ipcmessage *msg = NULL;
	s32 queue, timer, res;
	u64 since = so_time_us();

	queue = mqueue_create(queue_slots, sizeof(queue_slots) / sizeof(queue_slots[0]));
	if (queue < 0) {
		so_log("usbscan: no message queue (%d)", (int)queue);
		return -1;
	}
	memset(list, 0, sizeof(list));
	res = IOS_IoctlAsync(fd, USBV5_IOCTL_GETDEVICECHANGE, NULL, 0, list, sizeof(list), queue, &list_msg);
	if (res < 0) {
		so_log("usbscan: device list request refused (%d)", (int)res);
		mqueue_destroy(queue);
		return -1;
	}
	timer = TimerCreate(LIST_TIMEOUT_US, 0, queue, (int)LIST_TIMEOUT_MSG);
	if (timer < 0) {
		/* Without a timer the wait could last for ever; the request stays
		 * pending, so the queue is not destroyed. */
		so_log("usbscan: no timer (%d), not waiting for the list", (int)timer);
		return -1;
	}
	mqueue_recv(queue, &msg, 0);
	TimerDestroy(timer);
	if (msg != &list_msg) {
		so_log("usbscan: no device list after %u ms (the request stays pending)",
			(unsigned)((so_time_us() - since) / 1000));
		return -1;
	}
	mqueue_ack(msg, 0);	/* as usbstorage.c's __ven_change_thread does */
	res = (s32)list_msg.result;
	/* What usbstorage.c does after each list (USBStorage_UpdateRegisters_MainThread) */
	IOS_Ioctl(fd, USBV5_IOCTL_ATTACHFINISH, NULL, 0, NULL, 0);
	mqueue_destroy(queue);
	so_log("usbscan: device list: %d (%u us)", (int)res, (unsigned)(so_time_us() - since));
	return res;
}

static const char *endpoint_type(u8 attributes)
{
	static const char *const types[4] = {"control", "iso", "bulk", "interrupt"};
	return types[attributes & 3];
}

/* The descriptors after GETDEVPARAMS's header, each padded to 4 bytes as
 * usbstorage.c walks them. */
static void log_descriptors(void)
{
	const u8 *p = params_out + DESC_OFFSET;
	const u8 *end = params_out + PARAMS_OUT;

	while (p + 2 <= end && p[0] >= 2 && p + p[0] <= end) {
		switch (p[1]) {
		case USB_DT_DEVICE:
			if (p[0] < 18)
				break;
			so_log("usbscan:   device: bcdUSB [%02x %02x] class %02x/%02x/%02x ep0 %u idVendor [%02x %02x] "
				"idProduct [%02x %02x] bcdDevice [%02x %02x] configs %u",
				p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[17]);
			break;
		case USB_DT_CONFIG:
			if (p[0] < 9)
				break;
			so_log("usbscan:   config %u: wTotalLength [%02x %02x] interfaces %u attributes %02x power %u mA",
				p[5], p[2], p[3], p[4], p[7], 2u * p[8]);
			break;
		case USB_DT_INTERFACE:
			if (p[0] < 9)
				break;
			so_log("usbscan:   interface %u alt %u: class %02x/%02x/%02x endpoints %u",
				p[2], p[3], p[5], p[6], p[7], p[4]);
			break;
		case USB_DT_ENDPOINT:
			if (p[0] < 7)
				break;
			so_log("usbscan:   endpoint %02x %s: wMaxPacketSize [%02x %02x] interval %u",
				p[2], endpoint_type(p[3]), p[4], p[5], p[6]);
			break;
		default:
			so_log("usbscan:   descriptor type %02x, %u bytes", p[1], p[0]);
			break;
		}
		p += (p[0] + 3) & ~3;
	}
}

static void dump_params(void)
{
	static const char hex[] = "0123456789abcdef";
	char line[2 * DUMP_PER_LINE + 1];
	int at, i;

	for (at = 0; at < PARAMS_OUT; at += DUMP_PER_LINE) {
		for (i = 0; i < DUMP_PER_LINE && at + i < PARAMS_OUT; i++) {
			line[2 * i] = hex[params_out[at + i] >> 4];
			line[2 * i + 1] = hex[params_out[at + i] & 15];
		}
		line[2 * i] = '\0';
		so_log("usbscan:   %03x: %s", (unsigned)at, line);
	}
}

static void scan_device(s32 fd, const usb_device_entry *d, int index)
{
	s32 resumed, read;
	u64 t0, t1, t2;

	so_log("usbscan: device %d: id %08x, %04x:%04x, token %08x", index, (unsigned)d->device_id,
		(unsigned)d->vid, (unsigned)d->pid, (unsigned)d->token);
	if (d->vid == 0x0b95 && d->pid == 0x7720) {
		so_log("usbscan:   IOS's own LAN adapter: left alone");
		return;
	}

	memset(resume_in, 0, sizeof(resume_in));
	resume_in[0] = d->device_id;
	resume_in[2] = 1;
	memset(params_in, 0, sizeof(params_in));
	params_in[0] = (u32)d->device_id;
	params_in[2] = 0;	/* alternate setting 0 */
	memset(params_out, 0, sizeof(params_out));

	t0 = so_time_us();
	resumed = IOS_Ioctl(fd, USBV5_IOCTL_SUSPEND_RESUME, resume_in, sizeof(resume_in), NULL, 0);
	t1 = so_time_us();
	read = IOS_Ioctl(fd, USBV5_IOCTL_GETDEVPARAMS, params_in, sizeof(params_in), params_out, sizeof(params_out));
	t2 = so_time_us();
	so_log("usbscan:   resume %d (%u us), descriptors %d (%u us)", (int)resumed, (unsigned)(t1 - t0),
		(int)read, (unsigned)(t2 - t1));
	if (read < 0)
		return;
	log_descriptors();
	dump_params();
}

void so_usbscan_log(void)
{
	s32 fd;
	int n, i;

	so_log("usbscan: test H1 (docs/driver-layer)");
	if (USBStorage_Started()) {
		/* USB storage keeps a device list request of its own pending; a
		 * second one on the same handle is untried. */
		so_log("usbscan: USB storage is using the device list. For this test, load the game from SD with replays off");
		return;
	}
	fd = USB_Initialize();
	so_log("usbscan: /dev/usb/ven: %d", (int)fd);
	if (fd < 0)
		return;
	n = get_list(fd);
	if (n < 0)
		return;
	if (n > LIST_MAX) {
		so_log("usbscan: only the first %d", LIST_MAX);
		n = LIST_MAX;
	}
	for (i = 0; i < n; i++)
		scan_device(fd, &list[i], i);
	so_log("usbscan: done");
}
