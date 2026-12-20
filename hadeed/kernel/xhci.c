#include "xhci.h"
#include "pci.h"
#include "memory.h"
#include "input.h"
#include <stddef.h>

#define XHCI_VA 0xffff800105000000UL
#define RING_TRBS 256U
#define MAX_HID 4U

struct ring { uint64_t phys; unsigned enq; unsigned cycle; };
struct hid {
    int active; unsigned slot, dci, kind, report_len;
    struct ring ep0, intr;
    uint64_t input_phys, dev_phys, data_phys, report_phys;
    uint8_t prev[6];
};
static volatile uint32_t *regs;
static unsigned caplen, ctx_size, max_ports, db_off, rts_off;
static uint64_t dcbaa_phys, cmd_phys, event_phys, erst_phys;
static unsigned cmd_enq, cmd_cycle, event_deq, event_cycle;
static struct hid hids[MAX_HID];
static unsigned hid_count;
static int last_cmd_code, kbd_seen, mouse_seen; static unsigned last_cmd_slot;

static inline void outb(uint16_t p,uint8_t v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p):"memory");}
static void dbg(const char*s){while(*s)outb(0xE9u,(uint8_t)*s++);}
static void dbg_hex(uint64_t v,unsigned n){const char*h="0123456789abcdef";dbg("0x");
    for(int i=(int)n-1;i>=0;i--)outb(0xE9u,(uint8_t)h[(v>>((unsigned)i*4u))&0xFu]);}
static void zero(void*p,usize n){uint8_t*b=(uint8_t*)p;for(usize i=0;i<n;i++)b[i]=0;}
static uint32_t rd(unsigned off){return regs[off/4u];}
static void wr(unsigned off,uint32_t v){regs[off/4u]=v;}
static void wr64(unsigned off,uint64_t v){wr(off,(uint32_t)v);wr(off+4u,(uint32_t)(v>>32));}
static unsigned op(unsigned off){return caplen+off;}
static void barrier(void){__asm__ volatile("mfence":::"memory");}

static void ring_init(struct ring*r){
    r->phys=page_alloc(0); r->enq=0; r->cycle=1;
    if(!r->phys)return;
    zero((void*)(usize)r->phys,4096);
    uint32_t*link=(uint32_t*)(usize)(r->phys+(RING_TRBS-1u)*16u);
    link[0]=(uint32_t)r->phys; link[1]=(uint32_t)(r->phys>>32);
    link[2]=0; link[3]=(6u<<10)|2u|1u; /* Link TRB, toggle cycle */
}
static uint64_t ring_push(struct ring*r,uint64_t param,uint32_t status,uint32_t ctrl){
    uint32_t*t=(uint32_t*)(usize)(r->phys+r->enq*16u);
    uint64_t phys=r->phys+r->enq*16u;
    t[0]=(uint32_t)param; t[1]=(uint32_t)(param>>32); t[2]=status;
    barrier(); t[3]=ctrl|(r->cycle&1u); barrier();
    if(++r->enq>=RING_TRBS-1u){
        uint32_t*link=(uint32_t*)(usize)(r->phys+(RING_TRBS-1u)*16u);
        link[3]=(6u<<10)|2u|(r->cycle&1u); barrier();
        r->enq=0; r->cycle^=1u;
    }
    return phys;
}
static void doorbell(unsigned slot,unsigned target){
    barrier(); wr(db_off+slot*4u,target);
}
static int queue_hid(struct hid*h){
    if(!h->active)return -1;
    ring_push(&h->intr,h->report_phys, h->report_len,(1u<<10)|(1u<<5));
    doorbell(h->slot,h->dci);
    return 0;
}
static void push_text(struct desktop_input*s,char c){
    if(s->text_len<sizeof(s->text))s->text[s->text_len++]=c;
}
static char hid_ascii(unsigned usage,int shift){
    if(usage>=4u&&usage<=29u)return (char)((shift?'A':'a')+(int)usage-4);
    if(usage>=30u&&usage<=38u)return shift?")!@#$%^&*("[usage-30u]:(char)('1'+(int)usage-30);
    if(usage==39u)return shift?')':'0';
    switch(usage){
    case 40:return '\n'; case 42:return '\b'; case 43:return '\t'; case 44:return ' ';
    case 45:return shift?'_':'-'; case 46:return shift?'+':'=';
    case 47:return shift?'{':'['; case 48:return shift?'}':']';
    case 49:return shift?'|':'\\'; case 51:return shift?':':';';
    case 52:return shift?'"':'\''; case 53:return shift?'~':'`';
    case 54:return shift?'<':','; case 55:return shift?'>':'.';
    case 56:return shift?'?':'/';
    default:return 0;
    }
}
static void handle_report(struct hid*h,struct desktop_input*s){
    uint8_t*r=(uint8_t*)(usize)h->report_phys;
    if(h->kind==1u){ /* keyboard boot report */
        if(!kbd_seen){kbd_seen=1;dbg("XHCI_KBD_REPORT usage=");dbg_hex(r[2],2);dbg("\n");}
        int shift=(r[0]&0x22u)!=0;
        for(unsigned i=2;i<8u;i++){
            unsigned u=r[i]; if(!u)continue;
            int seen=0;
            for(unsigned j=0;j<6u;j++)if(h->prev[j]==u)seen=1;
            if(seen||!s)continue;
            if(u==41u)s->key=DESKTOP_KEY_ESCAPE;
            else if(u==79u)s->key=DESKTOP_KEY_RIGHT;
            else if(u==80u)s->key=DESKTOP_KEY_LEFT;
            else if(u==81u)s->key=DESKTOP_KEY_DOWN;
            else if(u==82u)s->key=DESKTOP_KEY_UP;
            else { char c=hid_ascii(u,shift); if(c)push_text(s,c); }
        }
        for(unsigned j=0;j<6u;j++)h->prev[j]=r[2u+j];
        if(s&&(r[0]&0x11u))s->key=DESKTOP_KEY_CTRL;
        if(s&&(r[0]&0x44u))s->key=DESKTOP_KEY_ALT;
    }else if(h->kind==2u&&s){ /* mouse boot report */
        if(!mouse_seen){mouse_seen=1;dbg("XHCI_MOUSE_REPORT dx=");dbg_hex(r[1],2);dbg("\n");}
        unsigned buttons=r[0]&7u;
        s->x+=(int)(int8_t)r[1]; s->y+=(int)(int8_t)r[2];
        s->pressed|=buttons&~s->buttons;
        s->released|=s->buttons&~buttons;
        s->buttons=buttons;
    }
}
static unsigned poll_event(struct desktop_input*s,int*code,unsigned*slot,unsigned*ep){
    uint32_t*t=(uint32_t*)(usize)(event_phys+event_deq*16u);
    if((t[3]&1u)!=event_cycle)return 0;
    unsigned type=(t[3]>>10)&0x3fu;
    *code=(int)(t[2]>>24); *slot=t[3]>>24; *ep=(t[3]>>16)&0x1fu;
    if(type==33u){last_cmd_code=*code;last_cmd_slot=*slot;}
    if(type==32u){
        for(unsigned i=0;i<hid_count;i++){
            struct hid*h=&hids[i];
            if(h->active&&h->slot==*slot&&h->dci==*ep){
                if(*code==1||*code==13)handle_report(h,s);
                queue_hid(h);
                break;
            }
        }
    }
    if(++event_deq>=RING_TRBS){event_deq=0;event_cycle^=1u;}
    wr64(rts_off+0x20u+0x18u,(event_phys+event_deq*16u)|(1u<<3));
    wr(op(0x04),rd(op(0x04))|0x18u);
    return type;
}
static int wait_event(unsigned want,unsigned slot,unsigned ep){
    for(unsigned i=0;i<20000000u;i++){
        int code=0; unsigned sl=0,e=0;
        unsigned type=poll_event(0,&code,&sl,&e);
        if(type==want&&(want==33u||(sl==slot&&e==ep)))
            return (code==1||code==13)?0:-code;
    }
    return -100;
}
static int command(uint64_t param,uint32_t ctrl,unsigned*slot_out){
    uint32_t*t=(uint32_t*)(usize)(cmd_phys+cmd_enq*16u);
    t[0]=(uint32_t)param; t[1]=(uint32_t)(param>>32); t[2]=0;
    barrier(); t[3]=ctrl|(cmd_cycle&1u); barrier();
    if(++cmd_enq>=RING_TRBS-1u){
        uint32_t*link=(uint32_t*)(usize)(cmd_phys+(RING_TRBS-1u)*16u);
        link[3]=(6u<<10)|2u|(cmd_cycle&1u); barrier();
        cmd_enq=0; cmd_cycle^=1u;
    }
    doorbell(0,0);
    int rc=wait_event(33u,0,0);
    if(slot_out)*slot_out=last_cmd_slot;
    return rc?rc:(last_cmd_code==1?0:-last_cmd_code);
}
static int control(struct hid*h,uint8_t type,uint8_t req,uint16_t val,
                   uint16_t idx,uint16_t len,int in){
    uint64_t setup=(uint64_t)type|((uint64_t)req<<8)|((uint64_t)val<<16)|
                   ((uint64_t)idx<<32)|((uint64_t)len<<48);
    unsigned trt=len?(in?3u:2u):0u;
    ring_push(&h->ep0,setup,8u,(2u<<10)|(1u<<6)|(trt<<16));
    if(len)ring_push(&h->ep0,h->data_phys,len,(3u<<10)|(in?(1u<<16):0u));
    ring_push(&h->ep0,0,0,(4u<<10)|(1u<<5)|((len&&in)?0u:(1u<<16)));
    doorbell(h->slot,1u);
    return wait_event(32u,h->slot,1u);
}
static uint32_t*ictx(struct hid*h,unsigned index){
    return (uint32_t*)(usize)(h->input_phys+index*ctx_size);
}
static void set_ep_ctx(uint32_t*c,unsigned type,unsigned maxpkt,
                       unsigned interval,struct ring*r){
    c[0]=interval<<16;
    c[1]=(type<<3)|(3u<<1)|(maxpkt<<16);
    c[2]=(uint32_t)r->phys|1u; c[3]=(uint32_t)(r->phys>>32);
    c[4]=(maxpkt&0xffffu)|(maxpkt<<16);
}
static int enumerate_port(unsigned port){
    unsigned po=op(0x400u+port*16u);
    uint32_t sc=rd(po);
    if(!(sc&1u))return 0;
    wr(po,(sc&~0x2e0000u)|0x200u|0x10u|(sc&0x2e0000u)); /* PP|PR, clear changes */
    int ready=0;
    for(unsigned i=0;i<2000000u;i++){
        sc=rd(po);
        if(!(sc&0x10u)&&(sc&2u)){ready=1;break;}
    }
    if(!ready){dbg("XHCI_PORT_RESET_FAIL ");dbg_hex(port,2);dbg("\n");return -1;}
    wr(po,sc|(sc&0x2e0000u));
    unsigned speed=(sc>>10)&0xfu;
    if(hid_count>=MAX_HID)return 0;
    struct hid*h=&hids[hid_count];
    zero(h,sizeof(*h));
    h->input_phys=page_alloc(0); h->dev_phys=page_alloc(0);
    h->data_phys=page_alloc(0); h->report_phys=page_alloc(0);
    ring_init(&h->ep0); ring_init(&h->intr);
    if(!h->input_phys||!h->dev_phys||!h->data_phys||!h->report_phys||
       !h->ep0.phys||!h->intr.phys)return -2;
    zero((void*)(usize)h->input_phys,4096);
    zero((void*)(usize)h->dev_phys,4096);
    unsigned slot=0;
    if(command(0,9u<<10,&slot)||!slot){dbg("XHCI_ENABLE_SLOT_FAIL\n");return -3;}
    h->slot=slot;
    ((uint64_t*)(usize)dcbaa_phys)[slot]=h->dev_phys;
    unsigned ep0pkt=speed==2u?8u:64u;
    uint32_t*slotctx=ictx(h,1u);
    slotctx[0]=(speed<<20)|(1u<<27);
    slotctx[1]=(port+1u)<<16;
    set_ep_ctx(ictx(h,2u),4u,ep0pkt,0,&h->ep0);
    ictx(h,0)[1]=3u; /* add slot + EP0 */
    if(command(h->input_phys,(11u<<10)|(slot<<24),0)){
        dbg("XHCI_ADDRESS_FAIL slot=");dbg_hex(slot,2);dbg("\n");return -4;}
    uint8_t*d=(uint8_t*)(usize)h->data_phys;
    if(control(h,0x80u,6u,0x0100u,0,18u,1)){
        dbg("XHCI_DEV_DESC_FAIL\n");return -5;}
    dbg("XHCI_DEVICE slot=");dbg_hex(slot,2);
    dbg(" vid=");dbg_hex((uint64_t)d[8]|((uint64_t)d[9]<<8),4);
    dbg(" pid=");dbg_hex((uint64_t)d[10]|((uint64_t)d[11]<<8),4);
    dbg(" class=");dbg_hex(d[4],2);dbg("\n");
    if(d[7]&&d[7]!=ep0pkt&&speed!=3u&&speed!=4u){
        set_ep_ctx(ictx(h,2u),4u,d[7],0,&h->ep0);
        ictx(h,0)[0]=0; ictx(h,0)[1]=2u;
        (void)command(h->input_phys,(13u<<10)|(slot<<24),0);
    }
    if(control(h,0x80u,6u,0x0200u,0,9u,1))return -6;
    unsigned total=(unsigned)d[2]|((unsigned)d[3]<<8);
    if(total>512u)total=512u;
    if(control(h,0x80u,6u,0x0200u,0,(uint16_t)total,1))return -7;
    unsigned cfg=d[5], iface=0, kind=0, epaddr=0, maxpkt=0, interval=0;
    int in_hid=0;
    for(unsigned off=0;off+2u<=total;){
        unsigned len=d[off], type=d[off+1u];
        if(len<2u||off+len>total)break;
        if(type==4u&&len>=9u){
            in_hid=d[off+5u]==3u&&(d[off+7u]==1u||d[off+7u]==2u);
            if(in_hid){iface=d[off+2u];kind=d[off+7u];}
        }else if(type==5u&&len>=7u&&in_hid&&(d[off+2u]&0x80u)&&
                 (d[off+3u]&3u)==3u&&!epaddr){
            epaddr=d[off+2u];
            maxpkt=(unsigned)d[off+4u]|((unsigned)d[off+5u]<<8);
            interval=d[off+6u];
        }
        off+=len;
    }
    if(!kind||!epaddr){dbg("XHCI_NOT_HID\n");return 0;}
    if(control(h,0x00u,9u,(uint16_t)cfg,0,0,0))return -8;
    (void)control(h,0x21u,0x0bu,0,(uint16_t)iface,0,0); /* boot protocol */
    (void)control(h,0x21u,0x0au,0,(uint16_t)iface,0,0); /* idle indefinite */
    h->kind=kind;
    h->dci=(epaddr&0xfu)*2u+1u;
    h->report_len=kind==1u?8u:4u;
    if(maxpkt&&maxpkt<h->report_len)h->report_len=maxpkt;
    unsigned xinterval;
    if(speed>=3u)xinterval=interval?interval-1u:0u;
    else{
        unsigned ms=interval?interval:10u; xinterval=0;
        while((1u<<xinterval)<ms*8u&&xinterval<15u)xinterval++;
    }
    zero((void*)(usize)h->input_phys,4096);
    slotctx=ictx(h,1u);
    slotctx[0]=(speed<<20)|(h->dci<<27);
    slotctx[1]=(port+1u)<<16;
    set_ep_ctx(ictx(h,h->dci+1u),7u,maxpkt?maxpkt:8u,xinterval,&h->intr);
    ictx(h,0)[1]=1u|(1u<<h->dci);
    if(command(h->input_phys,(12u<<10)|(slot<<24),0)){
        dbg("XHCI_CONFIG_EP_FAIL\n");return -9;}
    h->active=1; hid_count++;
    queue_hid(h);
    dbg(kind==1u?"XHCI_HID keyboard\n":"XHCI_HID mouse\n");
    return 1;
}
int xhci_probe_debug(void){
    struct pci_device devs[32]; struct pci_device*d=0; uint64_t bar=0;
    int n=pci_scan(pci_cfg_read32,0,devs,32);
    int stored=n<0?0:(n<32?n:32);
    for(int i=0;i<stored;i++)
        if(pci_kind_of(&devs[i])==PCI_XHCI){d=&devs[i];break;}
    if(!d){dbg("XHCI_NONE\n");return -1;}
    if(pci_bar_mmio(d,0,&bar)||pci_enable_device(pci_cfg_read32,pci_cfg_write32,0,d)){
        dbg("XHCI_ENABLE_FAIL\n");return -2;}
    if(map_mmio_pages_4k(bar&~0xFFFUL,XHCI_VA,16u)){dbg("XHCI_MAP_FAIL\n");return -2;}
    regs=(volatile uint32_t*)(usize)(XHCI_VA+(bar&0xFFFu));
    caplen=rd(0)&0xffu;
    uint32_t hcs1=rd(4),hcs2=rd(8),hcc1=rd(16);
    unsigned max_slots=hcs1&0xffu;
    if(max_slots>16u)max_slots=16u;
    max_ports=hcs1>>24;
    ctx_size=(hcc1&4u)?64u:32u;
    db_off=rd(20)&~3u; rts_off=rd(24)&~0x1fu;
    dbg("XHCI_HBA caplen=");dbg_hex(caplen,2);
    dbg(" slots=");dbg_hex(max_slots,2);
    dbg(" ports=");dbg_hex(max_ports,2);
    dbg(" ctx=");dbg_hex(ctx_size,2);dbg("\n");
    wr(op(0),rd(op(0))&~1u);
    for(unsigned i=0;i<2000000u&&!(rd(op(4))&1u);i++){}
    wr(op(0),rd(op(0))|2u);
    for(unsigned i=0;i<2000000u&&(rd(op(0))&2u);i++){}
    for(unsigned i=0;i<2000000u&&(rd(op(4))&(1u<<11));i++){}
    if(rd(op(4))&(1u<<11)){dbg("XHCI_CNR_STUCK\n");return -3;}
    dcbaa_phys=page_alloc(0); cmd_phys=page_alloc(0);
    event_phys=page_alloc(0); erst_phys=page_alloc(0);
    if(!dcbaa_phys||!cmd_phys||!event_phys||!erst_phys)return -4;
    zero((void*)(usize)dcbaa_phys,4096);
    zero((void*)(usize)cmd_phys,4096);
    zero((void*)(usize)event_phys,4096);
    zero((void*)(usize)erst_phys,4096);
    unsigned scratch=(((hcs2>>27)&31u)<<5)|((hcs2>>21)&31u);
    if(scratch){
        uint64_t arr=page_alloc(0);
        if(!arr)return -4;
        zero((void*)(usize)arr,4096);
        for(unsigned i=0;i<scratch;i++){
            uint64_t buf=page_alloc(0);
            if(!buf)return -4;
            ((uint64_t*)(usize)arr)[i]=buf;
        }
        ((uint64_t*)(usize)dcbaa_phys)[0]=arr;
    }
    uint32_t*link=(uint32_t*)(usize)(cmd_phys+(RING_TRBS-1u)*16u);
    link[0]=(uint32_t)cmd_phys; link[1]=(uint32_t)(cmd_phys>>32);
    link[3]=(6u<<10)|2u|1u;
    cmd_enq=0; cmd_cycle=1; event_deq=0; event_cycle=1;
    uint64_t*erst=(uint64_t*)(usize)erst_phys;
    erst[0]=event_phys; erst[1]=RING_TRBS;
    wr(op(0x38),max_slots);
    wr64(op(0x30),dcbaa_phys);
    wr64(op(0x18),cmd_phys|1u);
    wr(rts_off+0x20u+8u,1u);
    wr64(rts_off+0x20u+0x10u,erst_phys);
    wr64(rts_off+0x20u+0x18u,event_phys|(1u<<3));
    wr(rts_off+0x20u,0);
    wr(op(4),rd(op(4))|0x18u);
    wr(op(0),rd(op(0))|1u);
    for(unsigned i=0;i<2000000u&&(rd(op(4))&1u);i++){}
    if(rd(op(4))&1u){dbg("XHCI_RUN_FAIL\n");return -5;}
    for(unsigned port=0;port<max_ports;port++)(void)enumerate_port(port);
    dbg("XHCI_HID_COUNT ");dbg_hex(hid_count,2);dbg("\n");
    if(hid_count)dbg("XHCI_TEST=PASS\n");
    return hid_count?0:-6;
}
unsigned xhci_hid_count(void){return hid_count;}
void xhci_poll_input(struct desktop_input*s){
    if(!regs||!s)return;
    for(unsigned i=0;i<64u;i++){
        int code=0; unsigned slot=0,ep=0;
        if(!poll_event(s,&code,&slot,&ep))break;
    }
}
