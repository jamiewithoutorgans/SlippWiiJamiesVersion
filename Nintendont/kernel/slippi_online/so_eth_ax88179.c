/* slippi_online/so_eth_ax88179.c
 * ASIX AX88179 (0b95:1790), USB 2.0 high speed on a Wii (H1c). Set-up,
 * sending and finding received frames. Set-up and sending work on a Wii
 * (H2, 2026-11-30); receiving is UNTESTED.
 *
 * Re-implemented from Linux's drivers/net/usb/ax88179_178a.c (not copied);
 * each step names the Linux function it comes from. Left out, as nothing
 * here needs them yet: LEDs, EEE, wake-on-LAN, the EEPROM, checksum offload
 * (SlippWii computes its own) and multicast.
 *
 * The chip's registers are little-endian. A register is read or written with
 * a vendor control request: request = the register space (MAC or PHY), value
 * = the register (or the PHY's address), index = the byte count (or the PHY
 * register) (__ax88179_read_cmd, __ax88179_write_cmd).
 */
#define SO_FILE_ID "ax88179"
#include "so_eth.h"
#include "so_platform.h"
#include "usb.h"
#include "string.h"

#define ACCESS_MAC 0x01
#define ACCESS_PHY 0x02
#define PHY_ID 0x03

#define REG_RX_CTL 0x0b
#define  RX_CTL_DROPCRCERR 0x0100
#define  RX_CTL_IPE 0x0200	/* 2 bytes in front of each received frame, aligning its IP header */
#define  RX_CTL_START 0x0080
#define  RX_CTL_AP 0x0020	/* frames to our address */
#define  RX_CTL_AB 0x0008	/* broadcast */
#define REG_NODE_ID 0x10
#define REG_MEDIUM_STATUS_MODE 0x22
#define  MEDIUM_GIGAMODE 0x0001
#define  MEDIUM_FULL_DUPLEX 0x0002
#define  MEDIUM_EN_125MHZ 0x0008
#define  MEDIUM_RXFLOW_CTRLEN 0x0010
#define  MEDIUM_TXFLOW_CTRLEN 0x0020
#define  MEDIUM_RECEIVE_EN 0x0100
#define  MEDIUM_PS 0x0200
#define REG_PHYPWR_RSTCTL 0x26
#define  PHYPWR_RSTCTL_IPRL 0x0020
#define REG_RX_BULKIN_QCTRL 0x2e
#define REG_CLK_SELECT 0x33
#define  CLK_SELECT_BCS 0x01
#define  CLK_SELECT_ACS 0x02
#define PHY_PHYSR 0x11
#define  PHYSR_SMASK 0xc000
#define  PHYSR_GIGA 0x8000
#define  PHYSR_100 0x4000
#define  PHYSR_FULL 0x2000
#define  PHYSR_LINK 0x0400

#define RXHDR_CRC_ERR 0x20000000
#define RXHDR_DROP_ERR 0x80000000

#define LINK_WAIT_MS 5000
#define LINK_POLL_MS 100

#define VENDOR_IN (USB_CTRLTYPE_DIR_DEVICE2HOST | USB_CTRLTYPE_TYPE_VENDOR | USB_CTRLTYPE_REC_DEVICE)
#define VENDOR_OUT (USB_CTRLTYPE_DIR_HOST2DEVICE | USB_CTRLTYPE_TYPE_VENDOR | USB_CTRLTYPE_REC_DEVICE)

/* The bulk-in queue settings Linux uses (AX88179_BULKIN_SIZE): ctrl, timer
 * low, timer high, size, inter-frame gap. Index 0 at start-up; at high speed
 * 1 for a 1000 Mbit link, 2 for 100 Mbit, 3 otherwise (ax88179_link_reset).
 * They decide how long the chip holds received frames back: H3 measures that.
 * The chip's bulk-in transfers are up to 1024 * (size + 2) bytes (Linux's
 * rx_urb_size). SlippWii caps the size at 0x0e, 16 KB, where Linux has 0x12
 * to 0x18: nintendont's usbstorage.c never asks IOS for more than 16 KB in a
 * transfer (MAX_TRANSFER_SIZE_V5), and in H3 (2026-11-30) a 26 KB bulk-in
 * request never completed, under any of four settings. */
#define RX_SIZE_BYTE 0x0e
#define RX_SIZE (1024 * (RX_SIZE_BYTE + 2))
static const u8 bulkin[4][5] = {
	{7, 0x4f, 0, RX_SIZE_BYTE, 0xff},
	{7, 0x20, 3, RX_SIZE_BYTE, 0xff},
	{7, 0xae, 7, RX_SIZE_BYTE, 0xff},
	{7, 0xcc, 0x4c, RX_SIZE_BYTE, 8},
};

/* 0, or < 0: IOS's error, or -5 for a short transfer (IOS answers len + 8). */
static s32 reg(SoEthDev *dev, u8 type, u8 space, u16 value, u16 index, void *data, u16 len)
{
	s32 res = so_eth_ctrl(dev->info.id, type, space, value, index, data, len);
	return res < 0 ? res : res == len + 8 ? 0 : -5;
}

static s32 read_mac(SoEthDev *dev, u16 r, void *data, u16 len)
{
	return reg(dev, VENDOR_IN, ACCESS_MAC, r, len, data, len);
}

static s32 write_mac(SoEthDev *dev, u16 r, const void *data, u16 len)
{
	return reg(dev, VENDOR_OUT, ACCESS_MAC, r, len, (void *)data, len);
}

static s32 write_mac16(SoEthDev *dev, u16 r, u16 v)
{
	u8 le[2] = {(u8)v, (u8)(v >> 8)};
	return write_mac(dev, r, le, 2);
}

static s32 write_mac8(SoEthDev *dev, u16 r, u8 v)
{
	return write_mac(dev, r, &v, 1);
}

static s32 phy_status(SoEthDev *dev, u16 *physr)
{
	u8 le[2];
	s32 res = reg(dev, VENDOR_IN, ACCESS_PHY, PHY_ID, PHY_PHYSR, le, 2);
	*physr = (u16)(le[0] | le[1] << 8);
	return res;
}

static int match(const SoEthInfo *info)
{
	return info->vid == 0x0b95 && info->pid == 0x1790 && info->ep_in && info->ep_out;
}

/* Once the PHY has a link: the medium mode and the bulk-in settings for its
 * speed (ax88179_link_reset). */
static s32 link_up(SoEthDev *dev, u16 physr)
{
	u16 mode = MEDIUM_RECEIVE_EN | MEDIUM_TXFLOW_CTRLEN | MEDIUM_RXFLOW_CTRLEN;
	u8 tx_fifo[4];
	int q = 3, i;
	s32 res;

	/* Restart receiving until the chip's TX FIFO reads empty (bit 30 of
	 * register 0x8c in space 0x81), for at most 100 ms */
	for (i = 0; i < 10; i++) {
		if ((res = write_mac16(dev, REG_RX_CTL, 0)) < 0 ||
		    (res = write_mac16(dev, REG_RX_CTL, RX_CTL_DROPCRCERR | RX_CTL_IPE | RX_CTL_START | RX_CTL_AP | RX_CTL_AB)) < 0 ||
		    (res = reg(dev, VENDOR_IN, 0x81, 0x8c, 0, tx_fifo, 4)) < 0)
			return res;
		if (!(tx_fifo[3] & 0x40))
			break;
		so_sleep_us(10000);
	}
	if ((physr & PHYSR_SMASK) == PHYSR_GIGA) {
		mode |= MEDIUM_GIGAMODE | MEDIUM_EN_125MHZ;
		dev->mbps = 1000;
		q = 1;
	} else if ((physr & PHYSR_SMASK) == PHYSR_100) {
		mode |= MEDIUM_PS;
		dev->mbps = 100;
		q = 2;
	} else {
		dev->mbps = 10;
	}
	dev->full_duplex = (physr & PHYSR_FULL) != 0;
	if (dev->full_duplex)
		mode |= MEDIUM_FULL_DUPLEX;
	if ((res = write_mac(dev, REG_RX_BULKIN_QCTRL, bulkin[q], 5)) < 0)
		return res;
	return write_mac16(dev, REG_MEDIUM_STATUS_MODE, mode);
}

static int start(SoEthDev *dev)
{
	u16 physr = 0;
	s32 res;
	int waited;

	dev->mbps = 0;
	/* Power the PHY up (ax88179_reset) */
	if ((res = write_mac16(dev, REG_PHYPWR_RSTCTL, 0)) < 0 ||
	    (res = write_mac16(dev, REG_PHYPWR_RSTCTL, PHYPWR_RSTCTL_IPRL)) < 0)
		return res;
	so_sleep_us(500000);
	/* Clocks (ax88179_reset) */
	if ((res = write_mac8(dev, REG_CLK_SELECT, CLK_SELECT_ACS | CLK_SELECT_BCS)) < 0)
		return res;
	so_sleep_us(200000);
	/* The MAC address (ax88179_get_mac_addr) */
	if ((res = read_mac(dev, REG_NODE_ID, dev->mac, 6)) < 0)
		return res;
	/* Bulk-in queue, receive filter, medium mode as at start-up (ax88179_reset):
	 * our address and broadcast, not every multicast nor promiscuous */
	if ((res = write_mac(dev, REG_RX_BULKIN_QCTRL, bulkin[0], 5)) < 0 ||
	    (res = write_mac16(dev, REG_RX_CTL, RX_CTL_DROPCRCERR | RX_CTL_IPE | RX_CTL_START | RX_CTL_AP | RX_CTL_AB)) < 0 ||
	    (res = write_mac16(dev, REG_MEDIUM_STATUS_MODE, MEDIUM_RECEIVE_EN | MEDIUM_TXFLOW_CTRLEN | MEDIUM_RXFLOW_CTRLEN |
			MEDIUM_FULL_DUPLEX | MEDIUM_GIGAMODE)) < 0)
		return res;
	/* Wait for auto-negotiation to find a link (Linux learns of it from the
	 * interrupt endpoint, ax88179_status; at start-up a poll is enough) */
	for (waited = 0; waited < LINK_WAIT_MS; waited += LINK_POLL_MS) {
		if ((res = phy_status(dev, &physr)) < 0)
			return res;
		if (physr & PHYSR_LINK)
			break;
		so_sleep_us(LINK_POLL_MS * 1000);
	}
	so_log("ax88179: PHY status %04x after %d ms", physr, waited);
	if (!(physr & PHYSR_LINK))
		return 1;
	res = link_up(dev, physr);
	return res < 0 ? res : 0;
}

/* Two little-endian words: the frame's length; then 0, or 0x80008000 when
 * the transfer would be a whole number of bulk packets, which asks the chip
 * to pad it (ax88179_tx_fixup). */
static u32 tx_wrap(SoEthDev *dev, u8 *frame, u32 len)
{
	u8 *h = frame - 8;
	u32 pad = dev->info.max_packet && (len + 8) % dev->info.max_packet == 0 ? 0x80008000 : 0;
	h[0] = (u8)len;
	h[1] = (u8)(len >> 8);
	h[2] = (u8)(len >> 16);
	h[3] = (u8)(len >> 24);
	h[4] = (u8)pad;
	h[5] = (u8)(pad >> 8);
	h[6] = (u8)(pad >> 16);
	h[7] = (u8)(pad >> 24);
	return len + 8;
}

static u32 le32(const u8 *p)
{
	return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/* A transfer holds the frames, each padded to 8 bytes, then one little-endian
 * header word per frame (some are dummies of length 0), then a word giving
 * the number of headers (low 16 bits) and where they start (high 16 bits).
 * A header: the frame's length in bits 16 to 28, bit 29 a CRC error, bit 31
 * dropped. Each frame starts with 2 bytes of padding (RX_CTL_IPE)
 * (ax88179_rx_fixup). *pos holds the next header's number (high 16 bits) and
 * the next frame's offset (low 16). */
static int rx_next(SoEthDev *dev, const u8 *buf, u32 len, u32 *pos, const u8 **frame, u32 *frame_len)
{
	u32 count, hdr_off, k = *pos >> 16, off = *pos & 0xFFFF;
	(void)dev;
	if (len < 4 || len > 0xFFFF)
		return 0;
	count = le32(buf + len - 4) & 0xFFFF;
	hdr_off = le32(buf + len - 4) >> 16;
	if (count * 4 + hdr_off > len - 4)
		return 0;
	for (; k < count; k++) {
		u32 h = le32(buf + hdr_off + 4 * k);
		u32 n = (h >> 16) & 0x1FFF, padded = (n + 7) & ~7u;
		if (n == 0)
			continue;	/* a dummy header */
		if (off + n > hdr_off)
			return 0;	/* past the frames: a damaged transfer */
		if ((h & (RXHDR_CRC_ERR | RXHDR_DROP_ERR)) || n < 2 + 14) {
			off += padded;	/* a bad frame, or too short for Ethernet: skipped */
			continue;
		}
		*frame = buf + off + 2;
		*frame_len = n - 2;
		*pos = (k + 1) << 16 | (off + padded);
		return 1;
	}
	return 0;
}

s32 so_eth_ax88179_rx_queue(SoEthDev *dev, const u8 q[5])
{
	return write_mac(dev, REG_RX_BULKIN_QCTRL, q, 5);
}

const SoEthDriver so_eth_ax88179 = {"AX88179", match, start, 8, tx_wrap, RX_SIZE, rx_next};
