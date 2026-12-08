/*
 * devmap — device MMIO mapping with a per-untyped allocation cursor.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "devmap.h"
#include "elf_loader.h"
#include <burmalda/vgaconsole.h>

#define PAGE_BITS   12
#define PAGE_SIZE   (1UL << PAGE_BITS)
#define LP_BITS     21
#define LP_SIZE     (1UL << LP_BITS)

/* Cursor per device untyped: the physical address the kernel will hand
 * out on the next retype from that untyped.  Lazily seeded to the
 * untyped's base. */
static struct {
    bool      live;
    seL4_Word idx;      /* untyped index (bi-relative)  */
    seL4_Word next;     /* next paddr to be handed out  */
} _cur[DEVMAP_MAX_UNTYPED];

static int _last_untyped = -1;

int ferrix_devmap_last_untyped(void)
{
    return _last_untyped;
}

static void put(const char *s)
{
    const char *p = s;
    while (*p != '\0') seL4_DebugPutChar(*p++);
    burmalda_vga_emit(s, (seL4_Word)(p - s));
}

static void put_hex(seL4_Word v)
{
    static const char d[] = "0123456789abcdef";
    char buf[17];
    for (int i = 0; i < 16; i++) {
        buf[i] = d[(v >> ((15 - i) * 4)) & 0xf];
    }
    buf[16] = '\0';
    put("0x");
    put(buf);
}

/* Locate a device untyped covering [paddr, paddr+size). */
static bool find_device_untyped(seL4_BootInfo *bi, seL4_Word paddr,
                                seL4_Word size, seL4_Word *out_idx)
{
    seL4_Word count = bi->untyped.end - bi->untyped.start;
    for (seL4_Word i = 0; i < count; i++) {
        const seL4_UntypedDesc *d = &bi->untypedList[i];
        if (!d->isDevice) continue;
        seL4_Word up = d->paddr;
        seL4_Word us = (seL4_Word)1 << d->sizeBits;
        if (paddr >= up && paddr + size <= up + us) {
            *out_idx = i;
            return true;
        }
    }
    return false;
}

static bool cursor_get(seL4_BootInfo *bi, seL4_Word idx, seL4_Word *next)
{
    for (int i = 0; i < DEVMAP_MAX_UNTYPED; i++) {
        if (_cur[i].live && _cur[i].idx == idx) {
            *next = _cur[i].next;
            return true;
        }
    }
    /* First use: the untyped still starts at its own base. */
    for (int i = 0; i < DEVMAP_MAX_UNTYPED; i++) {
        if (!_cur[i].live) {
            _cur[i].live = true;
            _cur[i].idx  = idx;
            _cur[i].next = bi->untypedList[idx].paddr;
            *next = _cur[i].next;
            return true;
        }
    }
    return false;
}

static void cursor_set(seL4_Word idx, seL4_Word next)
{
    for (int i = 0; i < DEVMAP_MAX_UNTYPED; i++) {
        if (_cur[i].live && _cur[i].idx == idx) {
            _cur[i].next = next;
            return;
        }
    }
}

/* Consume [*next, paddr) by retyping throwaway untypeds.
 *
 * The gap caps must stay alive: deleting them would leave the parent
 * untyped childless and reset its free offset back to the region base. */
static bool skip_gap(seL4_BootInfo *bi, seL4_Word ut,
                     seL4_Word next, seL4_Word gap)
{
    seL4_Word cur = next;
    while (gap > 0) {
        /* seL4 requires a retype's offset to be aligned to its size.
         * Pick the largest chunk that fits both the remaining gap and
         * the current offset's alignment. */
        seL4_Word align = cur & (~cur + 1);
        if (align == 0) align = (seL4_Word)1 << 40;
        seL4_Word chunk = (seL4_Word)1 << PAGE_BITS;
        while ((chunk << 1) <= gap && (chunk << 1) <= align &&
               (chunk << 1) < ((seL4_Word)1 << 40)) {
            chunk <<= 1;
        }
        int k = PAGE_BITS;
        while (((seL4_Word)1 << k) < chunk) k++;
        seL4_CPtr slot = ferrix_alloc_slot(bi);
        if (slot == seL4_CapNull) return false;
        seL4_Error err = seL4_Untyped_Retype(
            ut, seL4_UntypedObject, (seL4_Word)k,
            seL4_CapInitThreadCNode, 0, 0, slot, 1);
        if (err != seL4_NoError) {
            ferrix_free_slot(slot);
            return false;
        }
        gap -= chunk;
        cur += chunk;
    }
    return gap == 0;
}

bool ferrix_devmap(seL4_BootInfo *bi, seL4_Word paddr, seL4_Word size,
                   seL4_Word vaddr, bool allow_large, seL4_Word *mapped_out)
{
    if (mapped_out != NULL) *mapped_out = 0;
    if (size == 0) return true;

    seL4_Word total = (size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    /* Device MMIO must never be mapped write-back.  QEMU ignores PAT/MTRR,
     * but real Intel chipsets do not: cached MMIO reads can return stale
     * 0xffffffff and cached writes can be dropped, which is exactly what
     * the Aula F75 / 8086:43ed controller showed. */

    seL4_Word idx;
    if (!find_device_untyped(bi, paddr, total, &idx)) {
        put("devmap: no device untyped for 0x");
        put_hex(paddr);
        put("+0x");
        put_hex(total);
        put("\n");
        return false;
    }
    _last_untyped = (int)idx;

    seL4_Word next;
    if (!cursor_get(bi, idx, &next)) return false;
    put("devmap: req="); put_hex(paddr);
    put(" total="); put_hex(total);
    put(" idx="); put_hex(idx);
    put(" base="); put_hex(bi->untypedList[idx].paddr);
    put(" bits="); put_hex(bi->untypedList[idx].sizeBits);
    put(" next="); put_hex(next);
    put(" gap="); put_hex(paddr - next);
    put("\n");

    if (paddr < next) {
        put("devmap: 0x");
        put_hex(paddr);
        put(" already consumed (next=0x");
        put_hex(next);
        put(")\n");
        return false;
    }

    seL4_Word ut = bi->untyped.start + idx;
    if (!skip_gap(bi, ut, next, paddr - next)) {
        put("devmap: gap skip failed\n");
        return false;
    }
    next = paddr;

    seL4_Word mapped = 0;

    /* Large pages, only when the target is 2 MiB aligned. */
    if (allow_large && (paddr & (LP_SIZE - 1)) == 0 && total >= LP_SIZE) {
        seL4_Word n_lp = total >> LP_BITS;
        bool ok = true;
        for (seL4_Word k = 0; k < n_lp; k++) {
            seL4_CPtr slot = ferrix_alloc_slot(bi);
            if (slot == seL4_CapNull) { ok = false; break; }
            seL4_Error err = seL4_Untyped_Retype(
                ut, seL4_X86_LargePageObject, LP_BITS,
                seL4_CapInitThreadCNode, 0, 0, slot, 1);
            if (err != seL4_NoError) { ferrix_free_slot(slot); ok = false; break; }
            err = elf_root_map_large_frame(bi, slot, vaddr + k * LP_SIZE,
                                           seL4_ReadWrite,
                                           seL4_X86_Uncacheable);
            if (err != seL4_NoError) { ferrix_free_slot(slot); ok = false; break; }
        }
        if (ok) mapped = n_lp * LP_SIZE;
        /* On failure the large-page retype did not consume the untyped
         * (the failing retype is the one that leaves the offset), so the
         * 4 KiB path below restarts from paddr. */
    }

    if (mapped < total) {
        seL4_Word n_4k = (total - mapped) >> PAGE_BITS;
        for (seL4_Word k = 0; k < n_4k; k++) {
            seL4_CPtr slot = ferrix_alloc_slot(bi);
            if (slot == seL4_CapNull) return false;
            seL4_Error err = seL4_Untyped_Retype(
                ut, seL4_X86_4K, PAGE_BITS,
                seL4_CapInitThreadCNode, 0, 0, slot, 1);
            if (err != seL4_NoError) {
                ferrix_free_slot(slot);
                put("devmap: 4K retype err=");
                put_hex(err);
                put("\n");
                return false;
            }
            seL4_Word va = vaddr + mapped + k * PAGE_SIZE;
            err = elf_root_map_frame(bi, slot, va, seL4_ReadWrite,
                                     seL4_X86_Uncacheable);
            if (k == 0 && err == seL4_NoError) {
                seL4_X86_Page_GetAddress_t ga = seL4_X86_Page_GetAddress(slot);
                put("devmap: first frame va="); put_hex(va);
                put(" paddr="); put_hex(ga.error == seL4_NoError ? ga.paddr : 0);
                put("\n");
            }
            if (err != seL4_NoError) {
                ferrix_free_slot(slot);
                put("devmap: 4K map err=");
                put_hex(err);
                put("\n");
                return false;
            }
        }
        mapped = total;
    }

    cursor_set(idx, paddr + mapped);
    if (mapped_out != NULL) *mapped_out = mapped;
    return true;
}
