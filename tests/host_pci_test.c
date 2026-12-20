#include <assert.h>
#include <stdio.h>
#include "pci.h"
struct mock{ uint8_t dev; uint32_t regs[16]; };
static struct mock mocks[3]={
    {1,{0x27238086,0,0x02800000}},
    {2,{0x4D511443,0,0x01080200}},
    {3,{0x100E8086,0,0x02000000}},
};
static uint32_t mock_read(void *ctx,uint8_t bus,uint8_t dev,uint8_t fn,uint8_t off){
    (void)ctx;(void)fn; if(bus) return 0xFFFFFFFF;
    for(int i=0;i<3;i++) if(mocks[i].dev==dev) return mocks[i].regs[off/4];
    return 0xFFFFFFFF;
}
int main(void){
    struct pci_device devs[16];
    int n=pci_scan(mock_read,0,devs,16);
    assert(n==3);
    assert(pci_kind_of(&devs[0])==PCI_WIFI);
    assert(pci_kind_of(&devs[1])==PCI_NVME);
    assert(pci_kind_of(&devs[2])==PCI_ETHERNET);
    for(int i=0;i<n;i++)
        printf("%02x:%02x.%d %04x:%04x %s\n",devs[i].bus,devs[i].dev,devs[i].fn,
               devs[i].vendor,devs[i].device,pci_kind_name(pci_kind_of(&devs[i])));
    printf("PCI_TEST=PASS\n");
    return 0;
}
