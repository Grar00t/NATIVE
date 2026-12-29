#include "nvme.h"
#include "pci.h"
#include "disk.h"
#include "dma.h"
#include "hw_io.h"
#include "memory.h"
#include "virtual_map.h"
#include <stddef.h>
#include <stdint.h>

#define QSIZE 64u
static volatile uint32_t *regs;
static unsigned stride_bytes;
static uint64_t data_phys;
static struct blkdev nvme_dev;
static unsigned next_cid = 1;

/* dead: a command timed out. Its completion may still arrive and its data
 * may still move, so the queue takes no further command. */
struct nvme_queue { uint64_t sq, cq; unsigned tail, head, phase, qid, dead; };
static struct nvme_queue admin_q, io_q;

static inline void outb(uint16_t p,uint8_t v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p):"memory");}
static void dbg(const char*s){while(*s)outb(0xE9u,(uint8_t)*s++);}
static void dbg_hex(uint64_t v,unsigned n){const char*h="0123456789abcdef";dbg("0x");
    for(int i=(int)n-1;i>=0;i--)outb(0xE9u,(uint8_t)h[(v>>((unsigned)i*4u))&0xFu]);}
static void zero(void*p,usize n){uint8_t*b=(uint8_t*)p;for(usize i=0;i<n;i++)b[i]=0;}
static uint32_t rd(unsigned off){return regs[off/4u];}
static void wr(unsigned off,uint32_t v){regs[off/4u]=v;}

/* slow: each poll also reads CSTS, which paces the wait for commands that
 * reach the medium and reports a controller fatal status. */
static int submit_wait(struct nvme_queue *q,uint8_t op,uint32_t nsid,uint64_t prp1,
                       uint32_t cdw10,uint32_t cdw11,uint32_t cdw12,int slow){
    if(q->dead) return -1;
    uint32_t *c=(uint32_t*)(usize)(q->sq+(uint64_t)q->tail*64u);
    zero(c,64);
    c[0]=(uint32_t)op|((next_cid++&0xFFFFu)<<16);
    c[1]=nsid;
    c[6]=(uint32_t)prp1; c[7]=(uint32_t)(prp1>>32);
    c[10]=cdw10; c[11]=cdw11; c[12]=cdw12;
    q->tail=(q->tail+1u)&(QSIZE-1u);
    __asm__ volatile("":::"memory");
    wr(0x1000u+(2u*q->qid)*stride_bytes,q->tail);
    volatile uint32_t *e=(volatile uint32_t*)(usize)(q->cq+(uint64_t)q->head*16u);
    for(unsigned i=0;i<10000000u;i++){
        if(slow&&(rd(0x1C)&2u)) break;
        uint32_t dw3=e[3];
        if(((dw3>>16)&1u)==q->phase){
            uint32_t status=dw3>>17;
            q->head++;
            if(q->head==QSIZE){q->head=0;q->phase^=1u;}
            wr(0x1000u+(2u*q->qid+1u)*stride_bytes,q->head);
            if(status){dbg("NVME_STATUS ");dbg_hex(status,4);dbg("\n");return -2;}
            __asm__ volatile("":::"memory");
            return 0;
        }
    }
    q->dead=1;
    return -1;
}
static int submit(struct nvme_queue *q,uint8_t op,uint32_t nsid,uint64_t prp1,
                  uint32_t cdw10,uint32_t cdw11,uint32_t cdw12){
    return submit_wait(q,op,nsid,prp1,cdw10,cdw11,cdw12,0);
}
static int nvme_read(void*ctx,uint64_t lba,uint32_t count,void*buf){
    (void)ctx; uint8_t*out=(uint8_t*)buf;
    if(!buf||!count||lba>=nvme_dev.sectors||count>nvme_dev.sectors-lba) return -1;
    while(count){
        uint32_t n=count>8u?8u:count;
        if(submit_wait(&io_q,0x02,1,data_phys,(uint32_t)lba,(uint32_t)(lba>>32),n-1u,1))
            return -1;
        uint8_t*src=(uint8_t*)(usize)data_phys;
        for(uint32_t i=0;i<n*512u;i++) out[i]=src[i];
        out+=n*512u; lba+=n; count-=n;
    }
    return 0;
}
/* At most 8 sectors a command: one page-aligned 4 KiB buffer, so PRP2 is 0. */
static int nvme_write(void*ctx,uint64_t lba,uint32_t count,const void*buf){
    (void)ctx; const uint8_t*in=(const uint8_t*)buf;
    if(!buf||!count||lba>=nvme_dev.sectors||count>nvme_dev.sectors-lba) return -1;
    while(count){
        uint32_t n=count>8u?8u:count;
        uint8_t*dst=(uint8_t*)(usize)data_phys;
        if(io_q.dead) return -1;
        for(uint32_t i=0;i<n*512u;i++) dst[i]=in[i];
        if(submit_wait(&io_q,0x01,1,data_phys,(uint32_t)lba,(uint32_t)(lba>>32),n-1u,1))
            return -1;
        in+=n*512u; lba+=n; count-=n;
    }
    return 0;
}
static int nvme_flush(void*ctx){
    (void)ctx;
    return submit_wait(&io_q,0x00,1,0,0,0,0,1)?-1:0;
}
int nvme_probe_debug(void){
    struct pci_device devs[32]; struct pci_device *d=0; uint64_t bar=0;
    int n=pci_scan(pci_cfg_read32,0,devs,32);
    int stored=n<0?0:(n<32?n:32);
    for(int i=0;i<stored;i++)
        if(pci_kind_of(&devs[i])==PCI_NVME){d=&devs[i];break;}
    if(!d){dbg("NVME_NONE\n");return -1;}
    if(pci_bar_mmio(d,0,&bar)||pci_enable_device(pci_cfg_read32,pci_cfg_write32,0,d)){
        dbg("NVME_ENABLE_FAIL\n");return -2;}
    if(map_mmio_pages_4k(bar&~0xFFFUL,NVME_VA,4)){dbg("NVME_MAP_FAIL\n");return -2;}
    regs=(volatile uint32_t*)(usize)(NVME_VA+(bar&0xFFFu));
    uint64_t cap=(uint64_t)rd(0x00)|((uint64_t)rd(0x04)<<32);
    stride_bytes=4u<<(unsigned)((cap>>32)&0xFu);
    dbg("NVME_CAP ");dbg_hex(cap,16);dbg(" vs=");dbg_hex(rd(0x08),8);
    dbg(" stride=");dbg_hex(stride_bytes,2);dbg("\n");
    hw_debug_str("NVME DMA64=1\n");
    if(((cap>>48)&0xFu)!=0u||((cap&0xFFFFu)+1u)<QSIZE||stride_bytes>(3u*4096u)/4u){
        dbg("NVME_CAP_UNSUPPORTED\n");return -2;}
    uint64_t asq=dma_alloc_pages_below(0u,HADEED_DMA_LIMIT_64BIT),
             acq=dma_alloc_pages_below(0u,HADEED_DMA_LIMIT_64BIT),
             iosq=dma_alloc_pages_below(0u,HADEED_DMA_LIMIT_64BIT),
             iocq=dma_alloc_pages_below(0u,HADEED_DMA_LIMIT_64BIT);
    data_phys=dma_alloc_pages_below(0u,HADEED_DMA_LIMIT_64BIT);
    if(!asq||!acq||!iosq||!iocq||!data_phys){dbg("NVME_ALLOC_FAIL\n");return -2;}
    wr(0x14,rd(0x14)&~1u);
    for(unsigned i=0;i<10000000u;i++) if(!(rd(0x1C)&1u)) goto disabled;
    dbg("NVME_DISABLE_TIMEOUT\n");return -2;
disabled:
    wr(0x24,(QSIZE-1u)|((QSIZE-1u)<<16));
    wr(0x28,(uint32_t)asq);wr(0x2C,(uint32_t)(asq>>32));
    wr(0x30,(uint32_t)acq);wr(0x34,(uint32_t)(acq>>32));
    wr(0x14,(6u<<16)|(4u<<20)|1u);
    for(unsigned i=0;i<10000000u;i++){
        if(rd(0x1C)&2u){dbg("NVME_FATAL\n");return -2;}
        if(rd(0x1C)&1u) goto ready;
    }
    dbg("NVME_READY_TIMEOUT\n");return -2;
ready:
    admin_q.sq=asq;admin_q.cq=acq;admin_q.tail=0;admin_q.head=0;
    admin_q.phase=1;admin_q.qid=0;
    io_q.sq=iosq;io_q.cq=iocq;io_q.tail=0;io_q.head=0;io_q.phase=1;io_q.qid=1;
    if(submit(&admin_q,0x06,0,data_phys,1,0,0)){
        dbg("NVME_IDENTIFY_CTRL_FAIL\n");return -2;}
    uint8_t *id=(uint8_t*)(usize)data_phys;
    uint32_t nn=(uint32_t)id[516]|((uint32_t)id[517]<<8)|
                ((uint32_t)id[518]<<16)|((uint32_t)id[519]<<24);
    dbg("NVME_CTRL nn=");dbg_hex(nn,8);dbg(" mn=");
    for(unsigned i=24;i<64;i++) if(id[i]>=0x20&&id[i]<0x7F) outb(0xE9u,id[i]);
    dbg("\n");
    if(nn<1u){dbg("NVME_NO_NAMESPACE\n");return -2;}
    zero(id,4096);
    if(submit(&admin_q,0x06,1,data_phys,0,0,0)){
        dbg("NVME_IDENTIFY_NS_FAIL\n");return -2;}
    uint64_t nsze=0;
    for(unsigned i=0;i<8;i++) nsze|=(uint64_t)id[i]<<(i*8u);
    unsigned flbas=id[26]&0xFu;
    const uint8_t *lp=id+128u+flbas*4u;
    uint32_t lbaf=(uint32_t)lp[0]|((uint32_t)lp[1]<<8)|((uint32_t)lp[2]<<16)|((uint32_t)lp[3]<<24);
    unsigned lbads=(lbaf>>16)&0xFFu;
    dbg("NVME_NS nsze=");dbg_hex(nsze,16);dbg(" lbads=");dbg_hex(lbads,2);dbg("\n");
    if(!nsze||lbads!=9u){dbg("NVME_SECTOR_SIZE_UNSUPPORTED\n");return -2;}
    if(submit(&admin_q,0x05,0,iocq,1u|((QSIZE-1u)<<16),1u,0)){
        dbg("NVME_CREATE_CQ_FAIL\n");return -2;}
    if(submit(&admin_q,0x01,0,iosq,1u|((QSIZE-1u)<<16),1u|(1u<<16),0)){
        dbg("NVME_CREATE_SQ_FAIL\n");return -2;}
    zero(id,4096);
    if(submit(&io_q,0x02,1,data_phys,0,0,0)){
        dbg("NVME_READ0_FAIL\n");return -2;}
    dbg("NVME_READ0 sig=");dbg_hex(id[510],2);dbg(" ");dbg_hex(id[511],2);dbg("\n");
    zero(&nvme_dev,sizeof(nvme_dev));
    nvme_dev.name[0]='n';nvme_dev.name[1]='v';nvme_dev.name[2]='m';
    nvme_dev.name[3]='e';nvme_dev.name[4]='0';
    nvme_dev.sectors=nsze;nvme_dev.sector_size=512;
    nvme_dev.read=nvme_read;nvme_dev.ctx=0;
    nvme_dev.write=nvme_write;nvme_dev.flush=nvme_flush;
    if(disk_register(&nvme_dev)<0){dbg("NVME_REGISTER_FAIL\n");return -2;}
    dbg("NVME_TEST=PASS\n");
    return 0;
}
