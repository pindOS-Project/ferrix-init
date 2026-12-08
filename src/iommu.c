/*
 * iommu — minimal VT-d setup for xHCI DMA.
 *
 * seL4 x86_64 IOMMU model:
 *   - IOSpace cap is minted from seL4_CapIOSpace with cap data
 *     (domainID << 32 | bus << 48 | dev << 56 | func << 61).
 *   - Four levels of IO page tables (48-bit IOVA) are installed at
 *     ioaddr 0 / 0 / PD base / PT base.
 *   - Each DMA frame is mapped with seL4_X86_Page_MapIO at its paddr.
 *
 * If the platform has no IOMMU, seL4_CapIOSpace is seL4_CapNull and we
 * simply do nothing; the driver then uses physical DMA as before.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <sel4/sel4.h>
#include <sel4/bootinfo.h>
#include <string.h>

#include "iommu.h"
#include "elf_loader.h"
#include <burmalda/vgaconsole.h>

#ifdef CONFIG_IOMMU

#define IOPT_SLOTS 512

static seL4_CPtr _iospace = seL4_CapNull;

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
    for (int i = 0; i < 16; i++) buf[i] = d[(v >> ((15 - i) * 4)) & 0xf];
    buf[16] = '\0';
    put("0x");
    put(buf);
}

static seL4_CPtr new_iopt(seL4_BootInfo *bi)
{
    return ferrix_retype(bi, seL4_X86_IOPageTableObject, 12);
}

/* seL4's VT-d code resolves an IOVA down to the first missing level.
 * Mapping an IOPT at a progressively finer alignment therefore builds
 * whatever hierarchy this IOMMU has (3 levels on QEMU, 4 on many real
 * chipsets) without having to know the depth in userspace. */
static int _aligns[6];
static int _n_aligns;
static seL4_CPtr _iopt_map[6][IOPT_SLOTS];

static void init_aligns(seL4_Word levels)
{
    if (levels < 2) levels = 4;
    if (levels > 6) levels = 6;
    _n_aligns = 0;
    for (int level = (int)levels - 2; level >= 0; level--) {
        int align = 12 + 9 * (level + 1);
        if (align < 64) _aligns[_n_aligns++] = align;
    }
}

static int align_level(int align)
{
    int level = (align - 12) / 9 - 1;
    if (level < 0) level = 0;
    if (level >= 6) level = 5;
    return level;
}

static bool map_iopt_at(seL4_BootInfo *bi, int align, seL4_Word paddr)
{
    seL4_Word idx = paddr >> align;
    int level = align_level(align);
    if (idx >= IOPT_SLOTS) return false;
    if (_iopt_map[level][idx] != seL4_CapNull) return true;

    seL4_CPtr pt = new_iopt(bi);
    if (pt == seL4_CapNull) {
        put("iommu: no IOPT cap align="); put_hex((seL4_Word)align);
        put(" idx="); put_hex(idx); put("\n");
        return false;
    }

    seL4_Word base = paddr & ~(((seL4_Word)1 << align) - 1);
    seL4_Error e = seL4_X86_IOPageTable_Map(pt, _iospace, base);
    put("iommu: IOPT align="); put_hex((seL4_Word)align);
    put(" idx="); put_hex(idx);
    put(" base="); put_hex(base);
    put(" err="); put_hex(e);
    put("\n");
    if (e == seL4_NoError || e == seL4_DeleteFirst) {
        _iopt_map[level][idx] = pt;
        return true;
    }
    /* FailedLookup means this IOMMU has no level at this depth. */
    return e == seL4_FailedLookup;
}

bool ferrix_iommu_init(seL4_BootInfo *bi, uint8_t bus, uint8_t dev, uint8_t func)
{
    if (seL4_CapIOSpace == seL4_CapNull) {
        put("iommu: no hardware IOSpace cap\n");
        return false;
    }

    /* seL4_X86_IOSpace_CapData: domainID[16:31], bus[8:15],
     * dev[3:7], func[0:2]. */
    seL4_Word data = ((seL4_Word)1  << 16) |
                     ((seL4_Word)bus  << 8) |
                     ((seL4_Word)dev  << 3) |
                     (seL4_Word)func;
    seL4_CPtr slot = ferrix_alloc_slot(bi);
    if (slot == seL4_CapNull) return false;

    seL4_Error e = seL4_CNode_Mint(
        seL4_CapInitThreadCNode, slot, seL4_WordBits,
        seL4_CapInitThreadCNode, seL4_CapIOSpace, seL4_WordBits,
        seL4_AllRights, data);
    if (e != seL4_NoError) {
        put("iommu: mint failed "); put_hex(e); put("\n");
        return false;
    }
    _iospace = slot;

    seL4_CPtr root = new_iopt(bi);
    if (root == seL4_CapNull) return false;
    e = seL4_X86_IOPageTable_Map(root, _iospace, 0);
    if (e != seL4_NoError) {
        put("iommu: root IOPT failed "); put_hex(e); put("\n");
        return false;
    }
    _iopt_map[0][0] = root;

    init_aligns(bi->numIOPTLevels);
    put("iommu: IOSpace for ");
    put_hex(bus); put(":"); put_hex(dev); put("."); put_hex(func);
    put(" levels="); put_hex((seL4_Word)bi->numIOPTLevels);
    put(" aligns="); put_hex((seL4_Word)_n_aligns);
    put("\n");
    return true;
}

bool ferrix_iommu_map_frame(seL4_BootInfo *bi, seL4_CPtr frame, seL4_Word paddr)
{
    if (_iospace == seL4_CapNull) return false;

    for (unsigned i = 0; i < (unsigned)_n_aligns; i++) {
        if (!map_iopt_at(bi, _aligns[i], paddr)) return false;
    }

    seL4_Error e = seL4_X86_Page_MapIO(
        frame, _iospace, seL4_AllRights, paddr);
    if (e != seL4_NoError) {
        put("iommu: MapIO failed "); put_hex(e);
        put(" paddr="); put_hex(paddr); put("\n");
        return false;
    }
    return true;
}

bool ferrix_iommu_ready(void) { return _iospace != seL4_CapNull; }

#else /* !CONFIG_IOMMU */

bool ferrix_iommu_init(seL4_BootInfo *bi, uint8_t bus, uint8_t dev, uint8_t func)
{
    (void)bi; (void)bus; (void)dev; (void)func;
    return false;
}

bool ferrix_iommu_map_frame(seL4_BootInfo *bi, seL4_CPtr frame, seL4_Word paddr)
{
    (void)bi; (void)frame; (void)paddr;
    return false;
}

bool ferrix_iommu_ready(void) { return false; }

#endif /* CONFIG_IOMMU */
