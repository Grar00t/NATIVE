#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "disk.h"
static uint8_t img[2048*512];
static int ram_read(void *ctx,uint64_t lba,uint32_t count,void *buf){
    (void)ctx; memcpy(buf,img+lba*512,count*512); return 0;
}
static void wr32(uint8_t *p,uint32_t v){ memcpy(p,&v,4); }
static void wr64(uint8_t *p,uint64_t v){ memcpy(p,&v,8); }
int main(void){
    img[446+4]=0xEE; img[510]=0x55; img[511]=0xAA;
    uint8_t *entries=img+2*512;
    const char *names[2]={"HADEED","DATA"};
    for(int i=0;i<2;i++){
        uint8_t *e=entries+i*128;
        e[0]=0xAF; e[16]=i+1;
        wr64(e+32,i?1024:34); wr64(e+40,i?2047:1023);
        for(int k=0;names[i][k];k++) e[56+k*2]=names[i][k];
    }
    uint8_t *h=img+512;
    memcpy(h,"EFI PART",8); wr32(h+8,0x00010000); wr32(h+12,92);
    wr64(h+24,1); wr64(h+32,2047); wr64(h+40,34); wr64(h+48,2014);
    wr64(h+72,2); wr32(h+80,128); wr32(h+84,128);
    wr32(h+88,hadeed_crc32(entries,128*128));
    wr32(h+16,hadeed_crc32(h,92));
    struct blkdev dev={"disk0",2048,512,ram_read,0};
    assert(disk_register(&dev)==0);
    struct partition parts[8];
    int n=partition_scan(&dev,parts,8);
    assert(n==2);
    assert(parts[0].first_lba==34&&parts[0].last_lba==1023);
    assert(!strcmp(parts[0].name,"HADEED"));
    assert(parts[1].first_lba==1024&&!strcmp(parts[1].name,"DATA"));
    printf("DISK_TEST=PASS parts=%d %s %llu-%llu %s %llu-%llu\n",n,
        parts[0].name,(unsigned long long)parts[0].first_lba,(unsigned long long)parts[0].last_lba,
        parts[1].name,(unsigned long long)parts[1].first_lba,(unsigned long long)parts[1].last_lba);
    return 0;
}
