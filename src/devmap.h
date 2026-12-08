/*
 * devmap — map device physical memory into the root vspace.
 *
 * seL4 hands out device memory from an untyped sequentially: every
 * Untyped_Retype consumes the next free bytes.  Two drivers mapping
 * different BARs that happen to live in the same device untyped must
 * therefore agree on how far that untyped has already been consumed.
 *
 * This module keeps a per-untyped cursor so callers can map arbitrary
 * ranges in any order.  vga.c and xhci.c both go through here.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <stdbool.h>

#define DEVMAP_MAX_UNTYPED 48

/* Map [paddr, paddr+size) at vaddr (size is rounded up to 4 KiB).
 * When allow_large is set and paddr is 2 MiB aligned, 2 MiB pages are
 * used first with a 4 KiB fallback.  On success *mapped_out (optional)
 * receives the number of bytes actually mapped. */
bool ferrix_devmap(seL4_BootInfo *bi, seL4_Word paddr, seL4_Word size,
                   seL4_Word vaddr, bool allow_large, seL4_Word *mapped_out);

/* Diagnostics: index of the last untyped used, or -1. */
int ferrix_devmap_last_untyped(void);
