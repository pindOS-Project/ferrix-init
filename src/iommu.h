/*
 * iommu — minimal VT-d setup for xHCI DMA (x86_64, seL4 pc99).
 *
 * A PCI device cannot DMA until an IOSpace for its BDF has a root page
 * table and every DMA frame has been mapped into that IOSpace at its
 * physical address (identity mapping).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>

/* Create an IOSpace for bus/dev/func.  Returns false if no IOMMU is present
 * (seL4_CapIOSpace is null, e.g. no DMAR in the firmware tables). */
bool ferrix_iommu_init(seL4_BootInfo *bi, uint8_t bus, uint8_t dev, uint8_t func);

/* Identity-map a 4K frame cap into the IOSpace for use as DMA. */
bool ferrix_iommu_map_frame(seL4_BootInfo *bi, seL4_CPtr frame, seL4_Word paddr);

bool ferrix_iommu_ready(void);
