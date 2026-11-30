/* slippi_online/so_usbscan.h
 * Hardware test H1 (docs/driver-layer/feasibility.md): logs every device the
 * Wii's /dev/usb/ven lists, with its descriptors, to learn whether IOS shows
 * a USB LAN adapter it has no driver of its own for.
 *
 * UNTESTED on a Wii.
 */
#ifndef SO_USBSCAN_H
#define SO_USBSCAN_H

/* Once, at start-up, with test_usb_scan=1 in config.ini. Blocks for at most
 * half a second waiting for the device list. */
void so_usbscan_log(void);

#endif
