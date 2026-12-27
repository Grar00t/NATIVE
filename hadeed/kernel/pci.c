#include "pci.h"
int pci_scan(pci_cfg_read_fn read,void *ctx,struct pci_device *out,int max){
    int total=0;
    if(!read||!out||max<=0) return -1;
    for(int bus=0;bus<256;bus++) for(int dev=0;dev<32;dev++) for(int fn=0;fn<8;fn++){
        uint32_t id=read(ctx,(uint8_t)bus,(uint8_t)dev,(uint8_t)fn,0x00);
        uint16_t vendor=(uint16_t)(id&0xFFFFu);
        if(vendor==0xFFFFu||vendor==0x0000u){ if(fn==0) break; else continue; }
        if(total<max){
            struct pci_device *d=&out[total];
            uint32_t cls=read(ctx,(uint8_t)bus,(uint8_t)dev,(uint8_t)fn,0x08);
            unsigned bars;
            d->bus=(uint8_t)bus; d->dev=(uint8_t)dev; d->fn=(uint8_t)fn;
            d->vendor=vendor; d->device=(uint16_t)(id>>16);
            d->command=(uint16_t)(read(ctx,(uint8_t)bus,(uint8_t)dev,(uint8_t)fn,0x04)&0xFFFFu);
            d->prog_if=(uint8_t)((cls>>8)&0xFFu);
            d->subclass=(uint8_t)((cls>>16)&0xFFu);
            d->class_code=(uint8_t)(cls>>24);
            d->header_type=(uint8_t)((read(ctx,(uint8_t)bus,(uint8_t)dev,(uint8_t)fn,0x0C)>>16)&0xFFu);
            bars=((d->header_type&0x7Fu)==0u)?6u:(((d->header_type&0x7Fu)==1u)?2u:0u);
            for(unsigned i=0;i<6u;i++)
                d->bar[i]=(i<bars)?read(ctx,(uint8_t)bus,(uint8_t)dev,(uint8_t)fn,(uint8_t)(0x10u+i*4u)):0u;
        }
        total++;
        if(fn==0&&!(read(ctx,(uint8_t)bus,(uint8_t)dev,0,0x0C)&0x00800000u)) break;
    }
    return total;
}
enum pci_kind pci_kind_of(const struct pci_device *d){
    if(!d) return PCI_OTHER;
    if(d->class_code==0x01&&d->subclass==0x08&&d->prog_if==0x02) return PCI_NVME;
    if(d->class_code==0x01&&d->subclass==0x06&&d->prog_if==0x01) return PCI_AHCI;
    if(d->class_code==0x02&&d->subclass==0x00) return PCI_ETHERNET;
    if(d->class_code==0x02&&d->subclass==0x80) return PCI_WIFI;
    if(d->class_code==0x0C&&d->subclass==0x03&&d->prog_if==0x30) return PCI_XHCI;
    if(d->class_code==0x03) return PCI_DISPLAY;
    return PCI_OTHER;
}
const char *pci_kind_name(enum pci_kind k){
    switch(k){
        case PCI_NVME: return "nvme"; case PCI_AHCI: return "ahci";
        case PCI_ETHERNET: return "ethernet"; case PCI_WIFI: return "wifi";
        case PCI_XHCI: return "xhci"; case PCI_DISPLAY: return "display";
        default: return "other";
    }
}
int pci_bar_mmio(const struct pci_device *d,unsigned index,uint64_t *address){
    uint32_t bar,type;
    unsigned bars;
    uint64_t addr;
    if(!d||!address) return -1;
    bars=((d->header_type&0x7Fu)==0u)?6u:(((d->header_type&0x7Fu)==1u)?2u:0u);
    if(index>=bars) return -1;
    bar=d->bar[index];
    if(bar&1u) return -1;
    type=(bar>>1)&3u;
    if(type==0u) addr=(uint64_t)(bar&~0xFu);
    else if(type==2u){
        if(index+1u>=bars) return -1;
        addr=(uint64_t)(bar&~0xFu)|((uint64_t)d->bar[index+1u]<<32);
    } else return -1;
    if(!addr) return -1;
    *address=addr;
    return 0;
}
int pci_enable_device(pci_cfg_read_fn read,pci_cfg_write_fn write,void *ctx,
                      const struct pci_device *d){
    uint32_t cmd;
    if(!read||!write||!d) return -1;
    cmd=read(ctx,d->bus,d->dev,d->fn,0x04)&0xFFFFu;
    cmd=(cmd&~1u)|0x0406u;
    write(ctx,d->bus,d->dev,d->fn,0x04,cmd);
    cmd=read(ctx,d->bus,d->dev,d->fn,0x04)&0xFFFFu;
    return ((cmd&0x0407u)==0x0406u)?0:-1;
}
