#include "ahci.h"
#include "pci.h"
#include "disk.h"
#include "memory.h"
#include <stddef.h>

#define AHCI_VA 0xffff800103000000UL
static volatile uint32_t *hba;
static uint64_t cmd_phys, data_phys;
static int ahci_port = -1;
static struct blkdev ahci_dev;

static inline void outb(uint16_t p,uint8_t v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p):"memory");}
static void dbg(const char*s){while(*s)outb(0xE9u,(uint8_t)*s++);}
static void dbg_hex(uint64_t v,unsigned n){const char*h="0123456789abcdef";dbg("0x");
    for(int i=(int)n-1;i>=0;i--)outb(0xE9u,(uint8_t)h[(v>>((unsigned)i*4u))&0xFu]);}
static void zero(void*p,usize n){uint8_t*b=(uint8_t*)p;for(usize i=0;i<n;i++)b[i]=0;}
static uint32_t rd(unsigned off){return hba[off/4u];}
static void wr(unsigned off,uint32_t v){hba[off/4u]=v;}
static unsigned poff(int port,unsigned off){return 0x100u+(unsigned)port*0x80u+off;}

static int port_stop(int port){
    uint32_t cmd=rd(poff(port,0x18));
    wr(poff(port,0x18),cmd&~1u);
    for(unsigned i=0;i<1000000u;i++)
        if(!(rd(poff(port,0x18))&0x8000u)) goto cr_clear;
    return -1;
cr_clear:
    cmd=rd(poff(port,0x18));
    wr(poff(port,0x18),cmd&~0x10u);
    for(unsigned i=0;i<1000000u;i++) if(!(rd(poff(port,0x18))&0x4000u)) return 0;
    return -1;
}
static int issue(int port,uint8_t command,uint64_t lba,uint16_t count,uint32_t bytes){
    uint32_t *hdr=(uint32_t*)(usize)cmd_phys;
    uint8_t *tbl=(uint8_t*)(usize)(cmd_phys+1280u);
    uint32_t *prdt=(uint32_t*)(usize)(cmd_phys+1280u+128u);
    for(unsigned i=0;i<1000000u;i++)
        if(!(rd(poff(port,0x20))&0x88u)) goto ready;
    return -1;
ready:
    zero(hdr,32); zero(tbl,256);
    hdr[0]=5u|(1u<<16); hdr[2]=(uint32_t)(cmd_phys+1280u);
    hdr[3]=(uint32_t)((cmd_phys+1280u)>>32);
    tbl[0]=0x27; tbl[1]=0x80; tbl[2]=command;
    tbl[4]=(uint8_t)lba; tbl[5]=(uint8_t)(lba>>8); tbl[6]=(uint8_t)(lba>>16);
    tbl[7]=0x40;
    tbl[8]=(uint8_t)(lba>>24); tbl[9]=(uint8_t)(lba>>32); tbl[10]=(uint8_t)(lba>>40);
    tbl[12]=(uint8_t)count; tbl[13]=(uint8_t)(count>>8);
    prdt[0]=(uint32_t)data_phys; prdt[1]=(uint32_t)(data_phys>>32);
    prdt[2]=0; prdt[3]=(bytes-1u)|(1u<<31);
    wr(poff(port,0x10),0xFFFFFFFFu);
    wr(poff(port,0x38),1u);
    for(unsigned i=0;i<10000000u;i++){
        if(rd(poff(port,0x10))&0x40000000u) return -2;
        if(!(rd(poff(port,0x38))&1u)){
            return (rd(poff(port,0x20))&0x21u)?-3:0;
        }
    }
    return -4;
}
static int ahci_read(void*ctx,uint64_t lba,uint32_t count,void*buf){
    (void)ctx; uint8_t*out=(uint8_t*)buf;
    while(count){
        uint32_t n=count>8u?8u:count;
        if(issue(ahci_port,0x25,lba,(uint16_t)n,n*512u)) return -1;
        uint8_t*src=(uint8_t*)(usize)data_phys;
        for(uint32_t i=0;i<n*512u;i++) out[i]=src[i];
        out+=n*512u; lba+=n; count-=n;
    }
    return 0;
}
int ahci_probe_debug(void){
    struct pci_device devs[32]; struct pci_device *d=0; uint64_t bar=0;
    int n=pci_scan(pci_cfg_read32,0,devs,32);
    int stored=n<0?0:(n<32?n:32);
    for(int i=0;i<stored;i++)
        if(pci_kind_of(&devs[i])==PCI_AHCI){d=&devs[i];break;}
    if(!d){dbg("AHCI_NONE\n");return -1;}
    if(pci_bar_mmio(d,5,&bar)||pci_enable_device(pci_cfg_read32,pci_cfg_write32,0,d)){
        dbg("AHCI_ENABLE_FAIL\n");return -2;}
    if(map_mmio_pages_4k(bar&~0xFFFUL,AHCI_VA,2)){dbg("AHCI_MAP_FAIL\n");return -2;}
    hba=(volatile uint32_t*)(usize)(AHCI_VA+(bar&0xFFFu));
    wr(0x04,rd(0x04)|(1u<<31));
    dbg("AHCI_HBA cap=");dbg_hex(rd(0x00),8);dbg(" pi=");dbg_hex(rd(0x0C),8);
    dbg(" vs=");dbg_hex(rd(0x10),8);dbg("\n");
    uint32_t pi=rd(0x0C);
    for(int port=0;port<32;port++){
        if(!(pi&(1u<<(unsigned)port))) continue;
        uint32_t ssts=rd(poff(port,0x28)), sig=rd(poff(port,0x24));
        dbg("AHCI_PORT ");dbg_hex((uint64_t)port,2);dbg(" ssts=");dbg_hex(ssts,8);
        dbg(" sig=");dbg_hex(sig,8);dbg("\n");
        if((ssts&0xFu)==3u&&sig==0x00000101u){ahci_port=port;break;}
    }
    if(ahci_port<0){dbg("AHCI_NO_SATA_DISK\n");return -1;}
    cmd_phys=page_alloc(0); data_phys=page_alloc(0);
    if(!cmd_phys||!data_phys){dbg("AHCI_ALLOC_FAIL\n");return -2;}
    zero((void*)(usize)cmd_phys,4096); zero((void*)(usize)data_phys,4096);
    if(port_stop(ahci_port)){dbg("AHCI_STOP_FAIL\n");return -2;}
    wr(poff(ahci_port,0x00),(uint32_t)cmd_phys);
    wr(poff(ahci_port,0x04),(uint32_t)(cmd_phys>>32));
    wr(poff(ahci_port,0x08),(uint32_t)(cmd_phys+1024u));
    wr(poff(ahci_port,0x0C),(uint32_t)((cmd_phys+1024u)>>32));
    wr(poff(ahci_port,0x30),0xFFFFFFFFu);
    wr(poff(ahci_port,0x10),0xFFFFFFFFu);
    wr(poff(ahci_port,0x14),0);
    uint32_t cmd=rd(poff(ahci_port,0x18));
    cmd=(cmd&~(0xFu<<28))|(1u<<28)|0x10u;
    wr(poff(ahci_port,0x18),cmd);
    wr(poff(ahci_port,0x18),rd(poff(ahci_port,0x18))|1u);
    if(issue(ahci_port,0xEC,0,0,512)){dbg("AHCI_IDENTIFY_FAIL\n");return -2;}
    uint16_t *id=(uint16_t*)(usize)data_phys;
    uint64_t sectors;
    if(id[83]&(1u<<10))
        sectors=(uint64_t)id[100]|((uint64_t)id[101]<<16)|
                ((uint64_t)id[102]<<32)|((uint64_t)id[103]<<48);
    else sectors=(uint64_t)id[60]|((uint64_t)id[61]<<16);
    dbg("AHCI_IDENTIFY sectors=");dbg_hex(sectors,16);dbg("\n");
    if(issue(ahci_port,0x25,0,1,512)){dbg("AHCI_READ0_FAIL\n");return -2;}
    uint8_t *sec=(uint8_t*)(usize)data_phys;
    dbg("AHCI_READ0 sig=");dbg_hex(sec[510],2);dbg(" ");dbg_hex(sec[511],2);dbg("\n");
    zero(&ahci_dev,sizeof(ahci_dev));
    ahci_dev.name[0]='a';ahci_dev.name[1]='h';ahci_dev.name[2]='c';
    ahci_dev.name[3]='i';ahci_dev.name[4]='0';
    ahci_dev.sectors=sectors; ahci_dev.sector_size=512;
    ahci_dev.read=ahci_read; ahci_dev.ctx=0;
    if(disk_register(&ahci_dev)<0){dbg("AHCI_REGISTER_FAIL\n");return -2;}
    dbg("AHCI_TEST=PASS\n");
    return 0;
}
