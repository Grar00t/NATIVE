#include "disk.h"
static uint16_t rd16(const uint8_t *p){ return p[0]|(p[1]<<8); }
static uint32_t rd32(const uint8_t *p){ return rd16(p)|((uint32_t)rd16(p+2)<<16); }
static uint64_t rd64(const uint8_t *p){ return rd32(p)|((uint64_t)rd32(p+4)<<32); }
static uint32_t crc_step(uint32_t s,const uint8_t *p,size_t n){
    for(size_t i=0;i<n;i++){ s^=p[i]; for(int k=0;k<8;k++) s=(s>>1)^(0xEDB88320u&(0u-(s&1))); }
    return s;
}
uint32_t hadeed_crc32(const void *d,size_t n){ return crc_step(0xFFFFFFFFu,d,n)^0xFFFFFFFFu; }
static struct blkdev *disks[8]; static int ndisks;
static bool streq(const char *a,const char *b){ while(*a&&*a==*b){a++;b++;} return *a==*b; }
int disk_register(struct blkdev *dev){
    if(!dev||!dev->read||dev->sector_size<512||dev->sector_size>4096) return -1;
    for(int i=0;i<ndisks;i++) if(streq(disks[i]->name,dev->name)) return -1;
    if(ndisks>=8) return -1;
    disks[ndisks]=dev; return ndisks++;
}
int disk_count(void){ return ndisks; }
struct blkdev *disk_get(int i){ return (i>=0&&i<ndisks)?disks[i]:0; }
static int scan_mbr(struct blkdev *dev,const uint8_t *sec,struct partition *out,int max){
    int n=0;
    for(int i=0;i<4&&n<max;i++){
        const uint8_t *e=sec+446+i*16;
        uint32_t first,count;
        if(!e[4]) continue;
        first=rd32(e+8); count=rd32(e+12);
        if(!count||first>=dev->sectors||count>dev->sectors-first) continue;
        struct partition *p=&out[n];
        for(size_t k=0;k<sizeof(*p);k++) ((uint8_t*)p)[k]=0;
        p->dev=dev; p->index=i+1; p->mbr_type=e[4]; p->bootable=(e[0]==0x80);
        p->first_lba=first; p->last_lba=(uint64_t)first+count-1U;
        n++;
    }
    return n;
}
static int scan_gpt(struct blkdev *dev,struct partition *out,int max){
    uint8_t sec[4096];
    if(dev->read(dev->ctx,1,1,sec)) return -1;
    const char *sig="EFI PART";
    for(int i=0;i<8;i++) if(sec[i]!=(uint8_t)sig[i]) return -1;
    uint32_t hsize=rd32(sec+12), hcrc=rd32(sec+16);
    if(hsize<92||hsize>dev->sector_size) return -1;
    uint8_t hdr[4096]; for(uint32_t i=0;i<hsize;i++) hdr[i]=sec[i];
    hdr[16]=hdr[17]=hdr[18]=hdr[19]=0;
    if(hadeed_crc32(hdr,hsize)!=hcrc) return -2;
    uint64_t elba=rd64(sec+72);
    uint32_t num=rd32(sec+80), esize=rd32(sec+84), ecrc=rd32(sec+88);
    if(esize<128||esize>512||num>1024) return -1;
    uint32_t state=0xFFFFFFFFu; uint64_t total=(uint64_t)num*esize, done=0;
    uint64_t table_secs=(total+dev->sector_size-1u)/dev->sector_size;
    if(elba>=dev->sectors||table_secs>dev->sectors-elba) return -1;
    for(uint64_t l=elba;done<total;l++){
        if(dev->read(dev->ctx,l,1,sec)) return -1;
        uint64_t chunk=total-done; if(chunk>dev->sector_size) chunk=dev->sector_size;
        state=crc_step(state,sec,(size_t)chunk); done+=chunk;
    }
    if((state^0xFFFFFFFFu)!=ecrc) return -3;
    int n=0;
    for(uint32_t i=0;i<num&&n<max;i++){
        uint64_t off=(uint64_t)i*esize;
        uint64_t l=elba+off/dev->sector_size;
        uint32_t so=(uint32_t)(off%dev->sector_size);
        uint8_t entry[512];
        if(dev->read(dev->ctx,l,1,sec)) return -1;
        for(uint32_t k=0;k<esize;k++){
            if(so>=dev->sector_size){
                if(dev->read(dev->ctx,l+1,1,sec)) return -1;
                so=0; l++;
            }
            entry[k]=sec[so++];
        }
        bool zero=true; for(int k=0;k<16;k++) if(entry[k]) zero=false;
        if(zero) continue;
        struct partition *p=&out[n];
        for(size_t k=0;k<sizeof(*p);k++) ((uint8_t*)p)[k]=0;
        p->dev=dev; p->index=i+1;
        for(int k=0;k<16;k++) p->type_guid[k]=entry[k];
        p->first_lba=rd64(entry+32); p->last_lba=rd64(entry+40);
        for(int k=0;k<36;k++){
            uint16_t c=rd16(entry+56+k*2);
            if(!c) break;
            p->name[k]=(c<128)?(char)c:'?';
        }
        n++;
    }
    return n;
}
int partition_scan(struct blkdev *dev,struct partition *out,int max){
    if(!dev||!out||max<=0) return -1;
    uint8_t sec[4096];
    if(dev->read(dev->ctx,0,1,sec)) return -1;
    if(sec[510]!=0x55||sec[511]!=0xAA) return -1;
    for(int i=0;i<4;i++) if(sec[446+i*16+4]==0xEE) return scan_gpt(dev,out,max);
    return scan_mbr(dev,sec,out,max);
}
