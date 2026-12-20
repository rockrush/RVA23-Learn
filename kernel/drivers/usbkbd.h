/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_USBKBD_H
#define RVA23_EFIBOOT_USBKBD_H

#include <stdint.h>

/* Initialise the xhci controller and enumerate a HID boot keyboard.
 * Returns 0 on success, -1 on failure. */
int usbkbd_init(void);

/* Poll the interrupt IN endpoint.  Fills an internal character queue. */
void usbkbd_poll(void);

/* Return one queued ASCII character, or 0 if none. */
char usbkbd_getc(void);

#endif /* RVA23_EFIBOOT_USBKBD_H */
