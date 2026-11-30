/* slippi_online/so_usbscan.h
 * Hardware tests H1, H2a and H2 (docs/driver-layer/): logs every device the
 * Wii's /dev/usb/ven lists, with its descriptors; reads an AX88179's
 * registers; and (H2) sets it up and times sending frames.
 *
 * UNTESTED on a Wii.
 */
#ifndef SO_USBSCAN_H
#define SO_USBSCAN_H

/* Once, at start-up, with test_usb_scan in config.ini: 1 for H1 and H2a (no
 * writes), 2 for H2 as well (sets an AX88179 up and sends frames; takes a few
 * seconds: the chip's set-up and its link). Each request has a timeout. */
void so_usbscan_log(int test);

#endif
