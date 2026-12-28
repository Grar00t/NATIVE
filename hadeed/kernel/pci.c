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

int pci_find_capability(pci_cfg_read_fn read,void *ctx,const struct pci_device *d,
                        uint8_t cap_id,uint8_t *out_offset){
    uint32_t status,ptr;
    unsigned hops=0u;
    if(!read||!d||!out_offset) return -1;
    status=(read(ctx,d->bus,d->dev,d->fn,0x04)>>16)&0xFFFFu;
    if((status&PCI_STATUS_CAP_LIST)==0u) return -1;
    ptr=read(ctx,d->bus,d->dev,d->fn,0x34)&0xFCu;
    while(ptr>=0x40u&&hops<48u){
        uint32_t hdr=read(ctx,d->bus,d->dev,d->fn,(uint8_t)ptr);
        uint8_t id=(uint8_t)(hdr&0xFFu);
        uint8_t next=(uint8_t)((hdr>>8)&0xFCu);
        if(id==cap_id){
            *out_offset=(uint8_t)ptr;
            return 0;
        }
        if(next==ptr) break;
        ptr=next;
        ++hops;
    }
    return -1;
}

int pci_enable_msi(pci_cfg_read_fn read,pci_cfg_write_fn write,void *ctx,
                   const struct pci_device *d,uint8_t vector,uint32_t dest_apic_id){
    uint8_t off=0u;
    uint32_t hdr,ctrl,addr,data,cmd;
    int is64;
    if(!read||!write||!d||vector<32u||dest_apic_id>0xFFu) return -1;
    if(pci_find_capability(read,ctx,d,PCI_CAP_ID_MSI,&off)!=0) return -1;
    if(off>0xF0u) return -1;
    hdr=read(ctx,d->bus,d->dev,d->fn,off);
    ctrl=(hdr>>16)&0xFFFFu;
    is64=(ctrl&(1u<<7))!=0u;
    if(is64&&off>0xECu) return -1;

    /* Disable MSI while updating address/data registers. */
    ctrl&=~0x0071u; /* clear Enable (bit 0) and MME (bits 6:4 -> 1 vector) */
    write(ctx,d->bus,d->dev,d->fn,off,(hdr&0xFFFFu)|(ctrl<<16));

    addr=0xFEE00000u|((dest_apic_id&0xFFu)<<12);
    data=(uint32_t)vector; /* Fixed delivery, edge triggered */
    write(ctx,d->bus,d->dev,d->fn,(uint8_t)(off+4u),addr);
    if(is64){
        write(ctx,d->bus,d->dev,d->fn,(uint8_t)(off+8u),0u);
        write(ctx,d->bus,d->dev,d->fn,(uint8_t)(off+12u),data);
    } else {
        write(ctx,d->bus,d->dev,d->fn,(uint8_t)(off+8u),data);
    }

    cmd=read(ctx,d->bus,d->dev,d->fn,0x04)&0xFFFFu;
    write(ctx,d->bus,d->dev,d->fn,0x04,cmd|PCI_CMD_INTX_DISABLE);

    ctrl|=0x0001u; /* MSI Enable */
    write(ctx,d->bus,d->dev,d->fn,off,(hdr&0xFFFFu)|(ctrl<<16));
    hdr=read(ctx,d->bus,d->dev,d->fn,off);
    return (((hdr>>16)&0x0001u)!=0u)?0:-1;
}

int pci_msix_inspect(pci_cfg_read_fn read,void *ctx,const struct pci_device *d,
                     struct pci_msix_info *out){
    uint8_t off=0u;
    uint32_t hdr,tbl,pba;
    if(!read||!d||!out) return -1;
    if(pci_find_capability(read,ctx,d,PCI_CAP_ID_MSIX,&off)!=0) return -1;
    if(off>0xF4u) return -1;
    hdr=read(ctx,d->bus,d->dev,d->fn,off);
    tbl=read(ctx,d->bus,d->dev,d->fn,(uint8_t)(off+4u));
    pba=read(ctx,d->bus,d->dev,d->fn,(uint8_t)(off+8u));
    if((tbl&7u)>=6u||(pba&7u)>=6u) return -1;
    out->cap_off=off;
    out->table_bir=(uint8_t)(tbl&7u);
    out->pba_bir=(uint8_t)(pba&7u);
    out->table_size=(uint16_t)(((hdr>>16)&0x07FFu)+1u);
    out->table_offset=tbl&~7u;
    out->pba_offset=pba&~7u;
    return 0;
}

void pci_msix_write_entry(volatile void *table_mmio,uint16_t entry,
                          uint8_t vector,uint32_t dest_apic_id,int masked){
    volatile uint32_t *e;
    if(!table_mmio) return;
    e=(volatile uint32_t *)((volatile unsigned char *)table_mmio+(unsigned long)entry*16ul);
    e[3]=1u; /* mask while updating */
    __asm__ volatile ("" : : : "memory");
    e[0]=0xFEE00000u|((dest_apic_id&0xFFu)<<12);
    e[1]=0u;
    e[2]=(uint32_t)vector;
    __asm__ volatile ("" : : : "memory");
    e[3]=masked?1u:0u;
    __asm__ volatile ("" : : : "memory");
}

int pci_msix_set_enable(pci_cfg_read_fn read,pci_cfg_write_fn write,void *ctx,
                        const struct pci_device *d,uint8_t cap_off,int enable){
    uint32_t hdr,ctrl,cmd;
    if(!read||!write||!d||cap_off<0x40u||cap_off>0xF4u||(cap_off&3u)!=0u) return -1;
    hdr=read(ctx,d->bus,d->dev,d->fn,cap_off);
    if((hdr&0xFFu)!=PCI_CAP_ID_MSIX) return -1;
    ctrl=(hdr>>16)&0xFFFFu;
    if(enable){
        cmd=read(ctx,d->bus,d->dev,d->fn,0x04)&0xFFFFu;
        write(ctx,d->bus,d->dev,d->fn,0x04,cmd|PCI_CMD_INTX_DISABLE);
        ctrl=(ctrl&~(1u<<14))|(1u<<15); /* Enable=1, Function Mask=0 */
    } else {
        ctrl&=~(1u<<15);
    }
    write(ctx,d->bus,d->dev,d->fn,cap_off,(hdr&0xFFFFu)|(ctrl<<16));
    hdr=read(ctx,d->bus,d->dev,d->fn,cap_off);
    return ((((hdr>>16)&(1u<<15))!=0u)==(enable!=0))?0:-1;
}
