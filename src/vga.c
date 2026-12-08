/*
 * ferrix-init — VGA framebuffer discovery and mapping.
 *
 * Parses the seL4 extra bootinfo for the GRUB multiboot framebuffer
 * header (SEL4_BOOTINFO_HEADER_X86_FRAMEBUFFER), maps the framebuffer
 * memory into the root task's address space (device untypeds + 2 MiB
 * large pages, 4 KiB fallback) and hands it to the burmalda console
 * renderer.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <sel4/types.h>
#include <sel4/arch/bootinfo_types.h>

#include <burmalda/vgaconsole.h>

#include "elf_loader.h"
#include "devmap.h"
#include "vga.h"

/* Root-vspace window for the framebuffer (well clear of userland
 * 0x20000000-0x30000000 and scratch 0x30000000). */
#define VGA_VADDR       0x48000000UL
#define VGA_MAX_BYTES   (8u * 1024 * 1024)
#define VGA_LP_SIZE     (1UL << 21)
#define VGA_PAGE_SIZE   (1UL << 12)

/* Layout of the multiboot2 framebuffer tag as passed by the kernel in
 * the SEL4_BOOTINFO_HEADER_X86_FRAMEBUFFER bootinfo chunk (the
 * seL4_X86_BootInfo_fb_t typedef is incomplete in libsel4). */
typedef struct {
    uint64_t addr;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t  bpp;
    uint8_t  type;
} __attribute__((packed)) ferrix_fb_info_t;

/* Root paging helpers are static in elf_loader.c; this thin wrapper is
 * implemented there (exported via vga.h). */

static void put(const char *s)
{
    while (*s) seL4_DebugPutChar(*s++);
}

static void put_hex(seL4_Word v)
{
    static const char d[] = "0123456789abcdef";
    for (int i = (int)(sizeof(v) * 2) - 1; i >= 0; i--) {
        seL4_DebugPutChar(d[(v >> (i * 4)) & 0xf]);
    }
}

static bool map_fb(seL4_BootInfo *bi, seL4_Word paddr, seL4_Word total)
{
    seL4_Word mapped = 0;
    if (!ferrix_devmap(bi, paddr, total, VGA_VADDR, true, &mapped)) {
        put("vga: framebuffer map failed\n");
        return false;
    }
    if (mapped < total) {
        put("vga: short framebuffer map\n");
        return false;
    }
    put("vga: mapped 0x");
    put_hex(paddr);
    put(" -> 0x");
    put_hex(VGA_VADDR);
    put("\n");
    return true;
}

int ferrix_vga_init(seL4_BootInfo *bi)
{
    seL4_Word base = (seL4_Word)bi + seL4_BootInfoFrameSize;
    seL4_Word end  = base + bi->extraLen;

    ferrix_fb_info_t fb = { 0 };
    bool have = false;
    for (seL4_Word p = base; p + sizeof(seL4_BootInfoHeader) <= end; ) {
        seL4_BootInfoHeader *h = (seL4_BootInfoHeader *)p;
        if (h->len < sizeof(seL4_BootInfoHeader) || p + h->len > end) break;
        if (h->id == SEL4_BOOTINFO_HEADER_X86_FRAMEBUFFER) {
            memcpy(&fb, (void *)(p + sizeof(seL4_BootInfoHeader)),
                   sizeof(fb));
            have = true;
        } else if (h->id == SEL4_BOOTINFO_HEADER_X86_VBE) {
            /* multiboot1 path: GRUB set a VBE linear mode per the
             * kernel's mb1 graphics header; extract the framebuffer
             * parameters from the passed VBE mode info block. */
            seL4_X86_BootInfo_VBE *vbe = (seL4_X86_BootInfo_VBE *)p;
            if (vbe->vbeMode != (seL4_Uint32)-1 &&
                vbe->vbeModeInfoBlock.vbe20.physBasePtr != 0) {
                fb.addr   = vbe->vbeModeInfoBlock.vbe20.physBasePtr;
                fb.pitch  = vbe->vbeModeInfoBlock.vbe_common.bytesPerScanLine;
                fb.width  = vbe->vbeModeInfoBlock.vbe12_part1.xRes;
                fb.height = vbe->vbeModeInfoBlock.vbe12_part1.yRes;
                fb.bpp    = vbe->vbeModeInfoBlock.vbe12_part1.bitsPerPixel;
                fb.type   = 1;                     /* direct color */
                have = true;
            }
        }
        if (h->id == 0) break;                    /* padding = end */
        p += h->len;
    }

    if (!have || fb.addr == 0 || fb.bpp != 32) {
        put("vga: no framebuffer in bootinfo (");
        if (have) {
            put("addr=0x"); put_hex(fb.addr);
            put(" bpp=");   put_hex(fb.bpp);
            put(" type=");  put_hex(fb.type);
        } else {
            put("header absent");
        }
        put(")\n");
        return -1;
    }

    seL4_Word total = (seL4_Word)fb.pitch * fb.height;
    if (total > VGA_MAX_BYTES) total = VGA_MAX_BYTES;

    if (!map_fb(bi, fb.addr, total)) {
        put("vga: FAILED to map framebuffer at 0x");
        put_hex(fb.addr);
        put("\n");
        return -1;
    }
    /* Mapping self-test: write and read back through the window. */
    volatile uint32_t *probe = (volatile uint32_t *)VGA_VADDR;
    probe[0] = 0xA5A51234;
    put("vga: probe readback 0x");
    put_hex(probe[0]);
    put(" (expect 0xa5a51234)\n");

    burmalda_vga_configure((uint32_t *)VGA_VADDR, fb.width, fb.height,
                           fb.pitch, fb.bpp);
    put("vga: console ready ");
    put_hex(fb.width);
    put("x");
    put_hex(fb.height);
    put("@");
    put_hex(fb.bpp);
    put("\n");
    return 0;
}
