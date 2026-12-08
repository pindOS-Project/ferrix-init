/*
 * pci — PCI configuration-space access via 0xCF8/0xCFC.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>

#include "pci.h"
#include "elf_loader.h"

#define PCI_ADDR  0xCF8
#define PCI_DATA  0xCFC

static seL4_CPtr _port_cap = seL4_CapNull;

static void put(const char *s) { while (*s != '\0') seL4_DebugPutChar(*s++); }

static void put_hex(seL4_Word v)
{
    static const char d[] = "0123456789abcdef";
    for (int i = (int)(sizeof(v) * 2) - 1; i >= 0; i--) {
        seL4_DebugPutChar(d[(v >> (i * 4)) & 0xf]);
    }
}

bool pci_init(seL4_BootInfo *bi)
{
    (void)bi;
    if (_port_cap != seL4_CapNull) return true;

    seL4_CPtr slot = ferrix_alloc_slot(bi);
    if (slot == seL4_CapNull) return false;

    /* One cap covering 0xCF8..0xCFF (address + data ports). */
    seL4_Error err = seL4_X86_IOPortControl_Issue(
        seL4_CapIOPortControl, PCI_ADDR, PCI_DATA + 3,
        seL4_CapInitThreadCNode, slot, seL4_WordBits);
    if (err != seL4_NoError) {
        ferrix_free_slot(slot);
        put("pci: IOPortControl_Issue failed err=");
        put_hex(err);
        put("\n");
        return false;
    }
    _port_cap = slot;
    return true;
}

static uint32_t cfg_addr(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    return (1u << 31)
         | ((uint32_t)bus << 16)
         | ((uint32_t)(dev & 0x1f) << 11)
         | ((uint32_t)(fn & 0x07) << 8)
         | (uint32_t)(off & 0xfc);
}

uint32_t pci_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    if (_port_cap == seL4_CapNull) return 0xFFFFFFFFu;
    seL4_X86_IOPort_Out32(_port_cap, PCI_ADDR, cfg_addr(bus, dev, fn, off));
    return (uint32_t)seL4_X86_IOPort_In32(_port_cap, PCI_DATA).result;
}

uint16_t pci_read16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t v = pci_read32(bus, dev, fn, (uint8_t)(off & 0xfc));
    return (uint16_t)((v >> ((off & 2) * 8)) & 0xffff);
}

uint8_t pci_read8(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
    uint32_t v = pci_read32(bus, dev, fn, (uint8_t)(off & 0xfc));
    return (uint8_t)((v >> ((off & 3) * 8)) & 0xff);
}

void pci_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v)
{
    if (_port_cap == seL4_CapNull) return;
    seL4_X86_IOPort_Out32(_port_cap, PCI_ADDR, cfg_addr(bus, dev, fn, off));
    seL4_X86_IOPort_Out32(_port_cap, PCI_DATA, v);
}

void pci_write16(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint16_t v)
{
    uint32_t cur = pci_read32(bus, dev, fn, (uint8_t)(off & 0xfc));
    uint32_t shift = (off & 2) * 8;
    cur = (cur & ~(0xffffu << shift)) | ((uint32_t)v << shift);
    pci_write32(bus, dev, fn, (uint8_t)(off & 0xfc), cur);
}

/* Size a 32-bit memory BAR.  Do not write BAR+4: for a 32-bit BAR that
 * register belongs to the next BAR, and clobbering it corrupts size=0. */
static void size_bar32(uint8_t bus, uint8_t dev, uint8_t fn,
                       uint8_t off, uint64_t *out_addr, uint64_t *out_size)
{
    uint32_t orig = pci_read32(bus, dev, fn, off);
    pci_write32(bus, dev, fn, off, 0xFFFFFFFFu);
    uint32_t mask = pci_read32(bus, dev, fn, off);
    pci_write32(bus, dev, fn, off, orig);

    *out_addr = orig & ~0xFULL;
    uint32_t sz = (~mask & 0xFFFFFFFFu) + 1u;
    if (sz == 0 || sz > (1u << 30)) {
        *out_size = 0;
    } else {
        *out_size = sz;
    }
}

/* Size a 64-bit memory BAR: write all ones, read the mask, restore. */
static void size_bar64(uint8_t bus, uint8_t dev, uint8_t fn,
                       uint8_t off, uint64_t *out_addr, uint64_t *out_size)
{
    uint32_t orig_lo = pci_read32(bus, dev, fn, off);
    uint32_t orig_hi = pci_read32(bus, dev, fn, (uint8_t)(off + 4));

    pci_write32(bus, dev, fn, off, 0xFFFFFFFFu);
    pci_write32(bus, dev, fn, (uint8_t)(off + 4), 0xFFFFFFFFu);

    uint32_t mask_lo = pci_read32(bus, dev, fn, off);
    uint32_t mask_hi = pci_read32(bus, dev, fn, (uint8_t)(off + 4));

    pci_write32(bus, dev, fn, off, orig_lo);
    pci_write32(bus, dev, fn, (uint8_t)(off + 4), orig_hi);

    uint64_t addr = ((uint64_t)orig_hi << 32) | (orig_lo & ~0xFULL);
    *out_addr = addr;

    uint64_t mask = ((uint64_t)mask_hi << 32) | (mask_lo & ~0xFULL);
    if (mask == 0) { *out_size = 0; return; }

    /* size = ~mask + 1 */
    uint64_t sz = (~mask) + 1;
    if (sz == 0 || sz > (1ULL << 32)) sz = 0;
    *out_size = sz;
}

bool pci_find_xhci_nth(int n, pci_dev_t *out)
{
    int seen = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int dev = 0; dev < 32; dev++) {
            uint16_t vendor = pci_read16((uint8_t)bus, (uint8_t)dev, 0, 0x00);
            if (vendor == 0xFFFF || vendor == 0x0000) continue;

            uint8_t hdr = pci_read8((uint8_t)bus, (uint8_t)dev, 0, 0x0E);
            int nfn = (hdr & 0x80) ? 8 : 1;

            for (int fn = 0; fn < nfn; fn++) {
                uint8_t cls  = pci_read8((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x0B);
                uint8_t sub  = pci_read8((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x0A);
                uint8_t prg  = pci_read8((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x09);

                if (cls != 0x0C || sub != 0x03 || prg != 0x30) continue;

                out->bus  = (uint8_t)bus;
                out->dev  = (uint8_t)dev;
                out->func = (uint8_t)fn;
                out->class_code = cls;
                out->subclass   = sub;
                out->prog_if    = prg;
                out->vendor = pci_read16((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x00);
                out->device = pci_read16((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x02);

                uint32_t bar0 = pci_read32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10);
                if (bar0 & 0x1) {          /* I/O space BAR: not what we want */
                    out->bar0_paddr = 0;
                    out->bar0_size  = 0;
                } else if ((bar0 & 0x6) == 0x4) {   /* 64-bit memory BAR */
                    size_bar64((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10,
                               &out->bar0_paddr, &out->bar0_size);
                } else {                   /* 32-bit memory BAR */
                    size_bar32((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, 0x10,
                               &out->bar0_paddr, &out->bar0_size);
                }
                if (seen++ == n) return true;
            }
        }
    }
    return false;
}

bool pci_find_xhci(pci_dev_t *out)
{
    return pci_find_xhci_nth(0, out);
}



/* Walk the PCI capability list (config offset 0x34).  A zero next pointer
 * terminates the list; guard against loops as well as malformed lists. */
uint8_t pci_find_capability(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t cap_id)
{
    uint8_t off = pci_read8(bus, dev, fn, 0x34);
    for (int i = 0; i < 48 && off >= 0x40; i++) {
        if (pci_read8(bus, dev, fn, off) == cap_id) return off;
        off = pci_read8(bus, dev, fn, off + 1);
    }
    return 0;
}
