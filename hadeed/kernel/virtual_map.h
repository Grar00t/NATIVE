#ifndef HADEED_VIRTUAL_MAP_H
#define HADEED_VIRTUAL_MAP_H

/* Every fixed address the desktop kernel maps above its heap, in order. A
 * region runs up to the next one, and no two may share a start: map_pages_4k
 * refuses a page that is already mapped to something else. */
#define FB_VIRTUAL         0xffff800100000000UL /* the screen, write-combining */
#define BACK_VIRTUAL       0xffff800102000000UL
#define AHCI_VA            0xffff800103000000UL
#define NVME_VA            0xffff800104000000UL
#define XHCI_VA            0xffff800105000000UL
#define E1000_VA           0xffff800106000000UL
#define HDA_VA             0xffff800107000000UL
#define VIRTIO_PCI_VA_BASE 0xffff800108000000UL
#define RTL_VA             0xffff80010a000000UL
#define APIC_LAPIC_VA      0xffff80010b000000UL
#define APIC_IOAPIC_VA     0xffff80010b001000UL /* 8 pages, one per MADT IOAPIC */
#define APIC_HPET_VA       0xffff80010b009000UL
#define CODEC_VIRTUAL      0xffff80010c000000UL
#define PAGING_TEST_VA     0xffff800110000000UL /* check_high_paging, 20 pages 2 MiB apart */

/* One driver mapping is at most one page table: 512 pages. */
#define VIRTUAL_REGION_MIN 0x200000UL
#define VIRTUAL_IN_ORDER(a, b) \
    _Static_assert((a) + VIRTUAL_REGION_MIN <= (b), #a " runs into " #b)
VIRTUAL_IN_ORDER(FB_VIRTUAL, BACK_VIRTUAL);
VIRTUAL_IN_ORDER(BACK_VIRTUAL, AHCI_VA);
VIRTUAL_IN_ORDER(AHCI_VA, NVME_VA);
VIRTUAL_IN_ORDER(NVME_VA, XHCI_VA);
VIRTUAL_IN_ORDER(XHCI_VA, E1000_VA);
VIRTUAL_IN_ORDER(E1000_VA, HDA_VA);
VIRTUAL_IN_ORDER(HDA_VA, VIRTIO_PCI_VA_BASE);
VIRTUAL_IN_ORDER(VIRTIO_PCI_VA_BASE, RTL_VA);
VIRTUAL_IN_ORDER(RTL_VA, APIC_LAPIC_VA);
VIRTUAL_IN_ORDER(APIC_LAPIC_VA, CODEC_VIRTUAL);
VIRTUAL_IN_ORDER(CODEC_VIRTUAL, PAGING_TEST_VA);

#endif
