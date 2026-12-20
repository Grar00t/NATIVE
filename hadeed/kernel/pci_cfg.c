#include "pci.h"
static inline void outb(uint16_t p,uint8_t v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline void outl(uint16_t p,uint32_t v){__asm__ volatile("outl %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline uint32_t inl(uint16_t p){uint32_t v;__asm__ volatile("inl %1,%0":"=a"(v):"Nd"(p):"memory");return v;}
uint32_t pci_cfg_read32(void *ctx,uint8_t bus,uint8_t dev,uint8_t fn,uint8_t off){
    (void)ctx;
    outl(0x0CF8u,0x80000000u|((uint32_t)bus<<16)|((uint32_t)dev<<11)|
         ((uint32_t)fn<<8)|(uint32_t)(off&0xFCu));
    return inl(0x0CFCu);
}
void pci_cfg_write32(void *ctx,uint8_t bus,uint8_t dev,uint8_t fn,uint8_t off,uint32_t value){
    (void)ctx;
    outl(0x0CF8u,0x80000000u|((uint32_t)bus<<16)|((uint32_t)dev<<11)|
         ((uint32_t)fn<<8)|(uint32_t)(off&0xFCu));
    outl(0x0CFCu,value);
}
static void dbg(const char *s){while(*s)outb(0xE9u,(uint8_t)*s++);}
static void dbg_hex(uint64_t v,unsigned digits){
    const char *h="0123456789abcdef";
    dbg("0x");
    for(int i=(int)digits-1;i>=0;i--) outb(0xE9u,(uint8_t)h[(v>>((unsigned)i*4u))&0xFu]);
}
void pci_probe_debug(void){
    struct pci_device devs[32];
    int n=pci_scan(pci_cfg_read32,0,devs,32);
    int stored=(n<0)?0:((n<32)?n:32);
    dbg("PCI_PROBE count="); dbg_hex((uint64_t)(uint32_t)n,2); dbg("\n");
    for(int i=0;i<stored;i++){
        enum pci_kind kind=pci_kind_of(&devs[i]);
        uint64_t bar=0;
        unsigned index=(kind==PCI_AHCI)?5u:0u;
        if(kind==PCI_OTHER) continue;
        dbg("PCI_DEVICE "); dbg(pci_kind_name(kind)); dbg(" ");
        dbg_hex(devs[i].bus,2); dbg(":"); dbg_hex(devs[i].dev,2);
        dbg("."); dbg_hex(devs[i].fn,1);
        dbg(" id="); dbg_hex(devs[i].vendor,4); dbg(":"); dbg_hex(devs[i].device,4);
        dbg(" class="); dbg_hex(devs[i].class_code,2); dbg_hex(devs[i].subclass,2);
        dbg_hex(devs[i].prog_if,2);
        dbg(" bar="); dbg_hex(pci_bar_mmio(&devs[i],index,&bar)?0u:bar,16);
        dbg("\n");
    }
}
