/*
 * xhci — USB host controller driver (xHCI 1.x) with HID boot keyboard.
 *
 * Scope: enough of the spec to bring up a keyboard on a modern board
 * with no PS/2 port.  Command/event rings, one interrupter, control
 * transfers over EP0, and one interrupt IN endpoint per keyboard.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>

/* Bring up the controller and configure the first HID boot keyboard.
 * irq_ctrl / cnode / notif are used to bind the xHCI MSI to the shared
 * console wake-up notification.  Returns 0 on success. */
int ferrix_usb_init(seL4_BootInfo *bi, seL4_CPtr irq_ctrl, seL4_CPtr notif,
                     seL4_CPtr irq_slot);

/* IRQ handler cap used for the xHCI MSI, or seL4_CapNull. */
seL4_CPtr ferrix_usb_irq_slot(void);

/* Non-blocking: next decoded ASCII byte, or -1. */
int ferrix_usb_trygetchar(void);

/* True once a keyboard endpoint is armed. */
bool ferrix_usb_ready(void);
