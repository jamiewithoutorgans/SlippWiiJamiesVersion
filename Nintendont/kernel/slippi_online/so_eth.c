/* slippi_online/so_eth.c
 * USB requests for SlippWii's own Ethernet drivers, and reading a device's
 * descriptors (see so_eth.h). UNTESTED on a Wii.
 *
 * The request layouts are Nintendont's usb.c's (__usb_control_message,
 * __usb_interrupt_bulk_message), which follow libogc's usb.c; they work on a
 * Wii from the kernel (H2a, 2026-11-30). Every buffer IOS reads or writes is
 * 32-byte aligned on its own: a misaligned input made IOS refuse requests
 * with -4 (H1, H1b).
 */
#define SO_FILE_ID "eth"
#include "so_eth.h"
#include "so_platform.h"
#include "usb.h"
#include "ipc.h"
#include "syscalls.h"
#include "string.h"

#define USBV5_IOCTL_CANCELENDPOINT 17	/* usb.c */
#define USBV5_IOCTL_CTRLMSG 18		/* usb.c */
#define USBV5_IOCTL_BULKMSG 21		/* usb.c */
#define USB_ENDPOINT_BULK 0x02		/* usbstorage.c */
#define REQUEST_TIMEOUT_US 100000
#define TIMEOUT_MSG ((struct ipcmessage *)2)
#define CTRL_MAX 64

#define IOS_ALIGNED __attribute__((aligned(32)))
typedef struct {
	struct ipcmessage msg IOS_ALIGNED;
	u32 queue_slots[4] IOS_ALIGNED;
	struct _usb_msg req IOS_ALIGNED;
	u8 data[CTRL_MAX] IOS_ALIGNED;	/* a control request's data */
	s32 cancel[8] IOS_ALIGNED;	/* CANCELENDPOINT's input */
} Io;

static Io *io;	/* on the IOS heap, never freed (a request that timed out may still write to it) */
static s32 fd = -1, queue = -1;
static int stuck;

s32 so_eth_usb_open(void)
{
	if (fd >= 0)
		return fd;
	/* (heap_alloc_aligned, not malloca: malloca shuts the Wii down when it fails) */
	io = io ? io : (Io *)heap_alloc_aligned(0, sizeof(Io), 32);
	if (!io)
		return -1;
	if (queue < 0)
		queue = mqueue_create(io->queue_slots, sizeof(io->queue_slots) / sizeof(io->queue_slots[0]));
	if (queue < 0)
		return queue;
	fd = USB_Initialize();
	return fd;
}

/* Waits for the reply to the request sent with io->msg, or for an IOS timer. */
static s32 wait_reply(u32 timeout_us)
{
	struct ipcmessage *msg = NULL, *late;
	s32 timer = TimerCreate((int)timeout_us, 0, queue, (int)TIMEOUT_MSG);
	if (timer < 0) {
		stuck = 1;	/* without a timer the wait could last for ever: don't wait, and the request stays pending */
		return SO_ETH_STUCK;
	}
	mqueue_recv(queue, &msg, 0);
	TimerDestroy(timer);
	if (msg != &io->msg) {
		stuck = 1;
		return SO_ETH_TIMED_OUT;
	}
	mqueue_ack(msg, 0);	/* as usbstorage.c's __ven_change_thread does */
	while (mqueue_recv(queue, &late, 1) >= 0)
		;	/* a timer that fired with the reply (as so_platform.c's so_event_wait drops it) */
	return (s32)io->msg.result;
}

s32 so_eth_usb_ioctl(s32 ioctl, void *in, u32 in_len, void *out, u32 out_len, u32 timeout_us)
{
	s32 res;
	if (stuck)
		return SO_ETH_TIMED_OUT;
	res = IOS_IoctlAsync(fd, ioctl, in, (s32)in_len, out, (s32)out_len, queue, &io->msg);
	return res < 0 ? res : wait_reply(timeout_us);
}

/* An ioctlv of io->req, laid out as usb.c lays out a control or bulk message:
 * the message, then the data. */
static s32 send_req(s32 ioctl, int to_host, void *data, u32 len, u32 timeout_us)
{
	s32 res;
	if (stuck)
		return SO_ETH_TIMED_OUT;
	io->req.vec[0].data = &io->req;
	io->req.vec[0].len = 64;
	io->req.vec[1].data = data;
	io->req.vec[1].len = len;
	res = IOS_IoctlvAsync(fd, ioctl, 2 - to_host, to_host, io->req.vec, queue, &io->msg);
	return res < 0 ? res : wait_reply(timeout_us);
}

s32 so_eth_ctrl(s32 id, u8 type, u8 request, u16 value, u16 index, void *data, u16 len)
{
	int to_host = (type & USB_CTRLTYPE_DIR_DEVICE2HOST) != 0;
	s32 res;
	if (len > CTRL_MAX)
		return -4;
	memset(&io->req, 0, sizeof(io->req));
	io->req.fd = id;
	io->req.ctrl.bmRequestType = type;
	io->req.ctrl.bmRequest = request;
	io->req.ctrl.wValue = value;
	io->req.ctrl.wIndex = index;
	io->req.ctrl.wLength = len;
	io->req.ctrl.rpData = io->data;
	memset(io->data, 0, sizeof(io->data));
	if (!to_host && len)
		memcpy(io->data, data, len);
	res = send_req(USBV5_IOCTL_CTRLMSG, to_host, io->data, len, REQUEST_TIMEOUT_US);
	if (to_host && len && res >= 0)
		memcpy(data, io->data, len);
	return res;
}

s32 so_eth_bulk(s32 id, u8 ep, void *buf, u32 len, u32 timeout_us)
{
	s32 res;
	memset(&io->req, 0, sizeof(io->req));
	io->req.fd = id;
	io->req.bulk.rpData = buf;
	io->req.bulk.wLength = (u16)len;
	io->req.bulk.bEndpoint = ep;
	res = send_req(USBV5_IOCTL_BULKMSG, (ep & USB_ENDPOINT_IN) != 0, buf, len, timeout_us);
	if (res == SO_ETH_TIMED_OUT && stuck) {
		/* Cancel it, the endpoint in the input's byte 8 as libogc's
		 * USBV5_CancelEndpoint places its codes (Nintendont's usb.c puts it
		 * in byte 11; which IOS reads is untested), then take its answer. */
		memset(io->cancel, 0, sizeof(io->cancel));
		io->cancel[0] = id;
		io->cancel[2] = (s32)ep << 24;
		so_log("eth: endpoint %02x timed out, cancel %d", ep,
			(int)IOS_Ioctl(fd, USBV5_IOCTL_CANCELENDPOINT, io->cancel, sizeof(io->cancel), NULL, 0));
		stuck = 0;
		if (wait_reply(REQUEST_TIMEOUT_US) == SO_ETH_TIMED_OUT)
			so_log("eth: no answer after the cancel either: no more requests");
		res = SO_ETH_TIMED_OUT;
	}
	return res;
}

/* The descriptors after GETDEVPARAMS's 20-byte header, each padded to 4
 * bytes, as usbstorage.c walks them; multi-byte fields big-endian (H1c). */
void so_eth_info(SoEthInfo *info, s32 id, const u8 *params)
{
	const u8 *p = params + 20, *end = params + SO_ETH_PARAMS;
	memset(info, 0, sizeof(*info));
	info->id = id;
	while (p + 2 <= end && p[0] >= 2 && p + p[0] <= end) {
		if (p[1] == USB_DT_DEVICE && p[0] >= 18) {
			info->vid = (u16)(p[8] << 8 | p[9]);
			info->pid = (u16)(p[10] << 8 | p[11]);
			info->bcd_device = (u16)(p[12] << 8 | p[13]);
		} else if (p[1] == USB_DT_INTERFACE && p[0] >= 9) {
			info->class = p[5];
			info->subclass = p[6];
			info->protocol = p[7];
		} else if (p[1] == USB_DT_ENDPOINT && p[0] >= 7) {
			u8 ep = p[2], type = p[3] & 3;
			if (type == USB_ENDPOINT_INTERRUPT && (ep & USB_ENDPOINT_IN) && !info->ep_intr)
				info->ep_intr = ep;
			else if (type == USB_ENDPOINT_BULK && (ep & USB_ENDPOINT_IN) && !info->ep_in)
				info->ep_in = ep;
			else if (type == USB_ENDPOINT_BULK && !(ep & USB_ENDPOINT_IN) && !info->ep_out) {
				info->ep_out = ep;
				info->max_packet = (u16)(p[4] << 8 | p[5]);
			}
		}
		p += (p[0] + 3) & ~3;
	}
}
