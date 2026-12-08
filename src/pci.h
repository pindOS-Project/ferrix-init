/*
 * pci — minimal PCI configuration-space access via 0xCF8/0xCFC.
 *
 * Only what the xHCI driver needs: find a controller by class code,
 * size its BAR, and turn on memory decoding + bus mastering.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t  bus, dev, func;
    uint8_t  class_code, subclass, prog_if;
    uint16_t vendor, device;
    uint64_t bar0_paddr;   /* 64-bit memory BAR (0 if unusable) */
    uint64_t bar0_size;
} pci_dev_t;

/* Acquire the I/O port caps for the config mechanism. */
bool pci_init(seL4_BootInfo *bi);

uint32_t pci_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
uint16_t pci_read16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
uint8_t  pci_read8 (uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void     pci_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v);
void     pci_write16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint16_t v);

/* Offset of the first capability with the given ID, or 0 if absent. */
uint8_t pci_find_capability(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t cap_id);

/* Find xHCI controllers (class 0x0C / subclass 0x03 / progIF 0x30). */
bool pci_find_xhci_nth(int n, pci_dev_t *out);
bool pci_find_xhci(pci_dev_t *out);  /* == pci_find_xhci_nth(0, out) */
