#define _POSIX_C_SOURCE 200809L
#include "mmr.h"
#include "../kspike/kspike.h"
#include "../engine/src/niyah_sha256.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef uint8_t Digest[32];
static Digest records[MMR_MAX_LEAVES], tree[2u*MMR_MAX_LEAVES];
static Digest *levels[MMR_HEIGHTS];
static const Digest zero;
static MmrWorkspace work;
static KSpikeScratch scratch;
static unsigned checks, accepted, rejected, compared, packets, parsed;
static void require(int good, const char *label) {
    ++checks;
    if (!good) { fprintf(stderr,"oracle: %s\n",label); exit(1); }
}
static void hash(const void *p,size_t n,uint8_t out[32]) {
    NiyahSha256 s; niyah_sha256_init(&s);
    if (!niyah_sha256_update(&s,p,n)) { fputs("reference SHA error\n",stderr); exit(1); }
    niyah_sha256_final(&s,out);
}
static void be32(uint8_t *p,uint32_t v) {
    for(unsigned i=0;i<4;++i) p[i]=(uint8_t)(v>>(24u-8u*i));
}
static void le32(uint8_t *p,uint32_t v) {
    for(unsigned i=0;i<4;++i) p[i]=(uint8_t)(v>>(8u*i));
}
static void be16(uint8_t *p,unsigned v) { p[0]=(uint8_t)(v>>8); p[1]=(uint8_t)v; }
static void pair(unsigned domain,const uint8_t *a,const uint8_t *b,uint8_t out[32]) {
    uint8_t data[65]; data[0]=(uint8_t)domain;
    memcpy(data+1,a,32); memcpy(data+33,b,32); hash(data,sizeof data,out);
}
static void build_reference(void) {
    static const char tag[]="NATIVE-MMR-oracle-record";
    uint8_t data[sizeof tag-1+4], leaf[33];
    memcpy(data,tag,sizeof tag-1);
    memset(records[1],255,32);
    for(unsigned i=0;i<32;++i) records[2][i]=(uint8_t)i;
    for(uint32_t i=3;i<MMR_MAX_LEAVES;++i) {
        be32(data+sizeof tag-1,i); hash(data,sizeof data,records[i]);
    }
    levels[0]=tree;
    for(uint32_t i=0;i<MMR_MAX_LEAVES;++i) {
        leaf[0]=0; memcpy(leaf+1,records[i],32); hash(leaf,sizeof leaf,levels[0][i]);
    }
    unsigned n=MMR_MAX_LEAVES;
    for(unsigned h=1;h<MMR_HEIGHTS;++h) {
        levels[h]=levels[h-1]+n; n/=2;
        for(unsigned i=0;i<n;++i) pair(1,levels[h-1][2*i],levels[h-1][2*i+1],levels[h][i]);
    }
}
static unsigned mountains(uint32_t count, Digest peaks[MMR_HEIGHTS],uint32_t offsets[MMR_HEIGHTS],unsigned heights[MMR_HEIGHTS]) {
    unsigned n=0; uint32_t offset=0;
    for(int h=(int)MMR_HEIGHTS-1;h>=0;--h) if(count&(1u<<(unsigned)h)) {
        offsets[n]=offset; heights[n]=(unsigned)h;
        memcpy(peaks[n],levels[h][offset>>(unsigned)h],32);
        offset+=1u<<(unsigned)h; ++n;
    }
    return n;
}
static void root_peaks(uint32_t count,Digest peaks[MMR_HEIGHTS],unsigned n,uint8_t out[32]) {
    Digest bag; uint8_t data[37]; memcpy(bag,n?peaks[n-1]:zero,32);
    while(n>1) { --n; pair(2,peaks[n-1],bag,bag); }
    data[0]=3; be32(data+1,count); memcpy(data+5,bag,32); hash(data,sizeof data,out);
}
static void reference_root(uint32_t count,uint8_t out[32]) {
    Digest peaks[MMR_HEIGHTS]; uint32_t offsets[MMR_HEIGHTS]; unsigned heights[MMR_HEIGHTS];
    unsigned n=mountains(count,peaks,offsets,heights); root_peaks(count,peaks,n,out);
}
static MmrProof proof_at(uint32_t count,uint32_t index) {
    MmrProof p={0}; uint32_t offsets[MMR_HEIGHTS]; unsigned heights[MMR_HEIGHTS];
    p.leaf_count=count; p.leaf_index=index;
    p.peak_count=mountains(count,p.peaks,offsets,heights);
    for(unsigned i=0;i<p.peak_count;++i) if(index>=offsets[i]&&index-offsets[i]<(1u<<heights[i])) {
        p.peak_index_in_bag=i; p.sibling_count=heights[i];
        for(unsigned h=0;h<heights[i];++h) memcpy(p.siblings[h],levels[h][(index>>h)^1u],32);
    }
    return p;
}
static void verify(const MmrProof *p,const uint8_t *record,const uint8_t *root,MmrStatus expected) {
    require(mmr_verify_proof(p,record,root,&work)==expected,"proof status");
    if(expected==MMR_OK) ++accepted; else ++rejected;
}
static int checkpoint(unsigned n) {
    return n<=130||n==255||n==256||n==257||n==1023||n==1024||n==1025||n==32767||n==32768||n==32769||n==65535;
}
static void oracle(void) {
    MmrState state,before; MmrSha256Workspace hw;
    Digest out,expected,old; uint8_t data[66];
    for(unsigned n=0;n<=65;++n) {
        for(unsigned i=0;i<n;++i) data[i]=(uint8_t)(i*37+n);
        hash(data,n,expected);
        require(mmr_sha256_short(data,n,out,&hw)==0&&!memcmp(out,expected,32),"SHA-256 length");
    }
    memset(out,0xa5,32); memcpy(old,out,32);
    require(mmr_sha256_short(data,66,out,&hw)==1,"invalid hash length");
    require(!memcmp(out,old,32),"invalid hash preserves output");
    require(mmr_sha256_short(NULL,1,out,&hw)==1,"invalid hash pointer");
    require(!memcmp(out,old,32),"invalid pointer preserves output");
    hash(NULL,0,expected);
    require(mmr_sha256_short(NULL,0,out,&hw)==0&&!memcmp(out,expected,32),"empty digest");
    mmr_init(&state);
    for(uint32_t count=0;count<=MMR_MAX_LEAVES;++count) {
        if(count) require(mmr_append(&state,records[count-1],&work)==MMR_OK,"append");
        if(!checkpoint(count)) continue;
        reference_root(count,expected);
        require(mmr_recompute_root(&state,out,&work)==MMR_OK,"root status");
        require(!memcmp(out,expected,32),"root digest");
        Digest peaks[MMR_HEIGHTS], expected_slots[MMR_HEIGHTS]={{0}};
        uint32_t offsets[MMR_HEIGHTS]; unsigned heights[MMR_HEIGHTS],n=mountains(count,peaks,offsets,heights);
        for(unsigned j=0;j<n;++j) memcpy(expected_slots[heights[j]],peaks[j],32);
        require(state.leaf_count==count&&!memcmp(state.peaks,expected_slots,sizeof expected_slots),"peak occupancy");
        ++compared;
        for(uint32_t i=0;i<count;++i) {
            int selected=count<=130||i==0||i==1||i==count/2||i==count-2||i==count-1;
            for(unsigned j=0;j<n&&!selected;++j) selected=i==offsets[j]||i==offsets[j]+(1u<<heights[j])-1u;
            if(selected) { MmrProof p=proof_at(count,i); verify(&p,records[i],expected,MMR_OK); }
        }
    }
    before=state; require(mmr_append(&state,zero,&work)==MMR_FULL,"capacity");
    require(!memcmp(&state,&before,sizeof state),"capacity atomicity");
    reference_root(13,expected); MmrProof original=proof_at(13,0),p;
    const uint32_t vals[5][5]={{0,14,65536,UINT32_MAX,0},{1,13,UINT32_MAX,0,0},{1,3,16,UINT32_MAX,0},{0,2,4,16,UINT32_MAX},{0,2,4,16,UINT32_MAX}};
    const unsigned counts[]={4,3,4,5,5};
    for(unsigned f=0;f<5;++f) for(unsigned j=0;j<counts[f];++j) {
        p=original; uint32_t *fields[]={&p.leaf_count,&p.leaf_index,&p.peak_index_in_bag,&p.sibling_count,&p.peak_count};
        *fields[f]=vals[f][j]; verify(&p,records[0],expected,MMR_INVALID);
    }
    for(unsigned i=0;i<32;++i) {
        memcpy(out,records[0],32); out[i]^=1; verify(&original,out,expected,MMR_INVALID);
        memcpy(out,expected,32); out[i]^=1; verify(&original,records[0],out,MMR_INVALID);
    }
    for(unsigned i=0;i<MMR_HEIGHTS;++i) {
        p=original; p.siblings[i][0]^=1; verify(&p,records[0],expected,MMR_INVALID);
        p=original; p.peaks[i][0]^=1; verify(&p,records[0],expected,MMR_INVALID);
    }
    const unsigned indices[]={0,8,12};
    for(unsigned j=0;j<3;++j) for(unsigned z=0;z<3;++z) {
        p=proof_at(13,indices[j]); memset(p.peaks[z],0,32);
        root_peaks(13,p.peaks,p.peak_count,expected);
        MmrStatus status=z==p.peak_index_in_bag?MMR_INVALID:MMR_OK;
        verify(&p,records[indices[j]],expected,status);
        if(status==MMR_OK) {
            Digest skip[MMR_HEIGHTS]; unsigned n=0;
            for(unsigned i=0;i<p.peak_count;++i) if(memcmp(p.peaks[i],zero,32)) memcpy(skip[n++],p.peaks[i],32);
            root_peaks(13,skip,n,expected); verify(&p,records[indices[j]],expected,MMR_INVALID);
        }
    }
    Digest peaks[MMR_HEIGHTS]; uint32_t offsets[MMR_HEIGHTS]; unsigned heights[MMR_HEIGHTS];
    unsigned n=mountains(13,peaks,offsets,heights);
    mmr_init(&state); state.leaf_count=13;
    for(unsigned i=0;i<n;++i) {
        if(offsets[i]==12) memset(peaks[i],0,32);
        memcpy(state.peaks[heights[i]],peaks[i],32);
    }
    root_peaks(13,peaks,n,expected);
    require(mmr_recompute_root(&state,out,&work)==MMR_OK&&!memcmp(out,expected,32),"occupied zero peak");
    state.peaks[1][0]=1; before=state; memset(out,0xa5,32); memcpy(old,out,32);
    require(mmr_append(&state,zero,&work)==MMR_INVALID,"noncanonical state");
    require(!memcmp(&state,&before,sizeof state),"invalid append atomicity");
    require(mmr_recompute_root(&state,out,&work)==MMR_INVALID&&!memcmp(out,old,32),"invalid root atomicity");
}
static void hex(FILE *f,const uint8_t *p,size_t n) { for(size_t i=0;i<n;++i) fprintf(f,"%02x",(unsigned)p[i]); }
static void path(char *out,size_t cap,const char *a,const char *b) {
    int n=snprintf(out,cap,"%s/%s",a,b); if(n<0||(size_t)n>=cap) { fputs("path too long\n",stderr); exit(1); }
}
static void folder(const char *p) { if(mkdir(p,0700)&&errno!=EEXIST) { perror(p); exit(1); } }
static FILE *open_out(const char *p) { FILE *f=fopen(p,"wb"); if(!f) { perror(p); exit(1); } return f; }
static void close_out(FILE *f) { int bad=ferror(f); if(fclose(f)||bad) { fputs("write failed\n",stderr); exit(1); } }
static void write_bytes(const char *p,const void *bytes,size_t n) {
    FILE *f=open_out(p); if(fwrite(bytes,1,n,f)!=n) { perror(p); exit(1); } close_out(f);
}
#define MAX_PACKET 1200u
static size_t payload(uint8_t *p,const MmrProof *proof,const uint8_t *record) {
    memcpy(p,"KSP1",4); p[4]=1; memset(p+5,0,3);
    be32(p+8,proof->leaf_count); be32(p+12,proof->leaf_index);
    p[16]=(uint8_t)proof->peak_index_in_bag; p[17]=(uint8_t)proof->sibling_count; p[18]=(uint8_t)proof->peak_count; p[19]=0;
    memcpy(p+20,record,32); size_t n=52;
    for(unsigned i=0;i<proof->sibling_count;++i) { memcpy(p+n,proof->siblings[i],32); n+=32; }
    for(unsigned i=0;i<proof->peak_count;++i) { memcpy(p+n,proof->peaks[i],32); n+=32; }
    return n;
}
static size_t frame(uint8_t *p,const uint8_t *body,size_t n,unsigned tags,unsigned type) {
    static const uint8_t mac[]={2,0,0,0,0,1,2,0,0,0,0,2};
    memcpy(p,mac,sizeof mac); be16(p+12,tags?0x88a8:type); size_t at=14;
    for(unsigned i=0;i<tags;++i) { be16(p+at,i+1); be16(p+at+2,i+1<tags?0x8100:type); at+=4; }
    if(n) memcpy(p+at,body,n);
    return at+n;
}
typedef struct { char dir[4096]; FILE *manifest; KSpikePolicy policy; unsigned count; } Fixture;
static void begin_fixture(Fixture *f,const char *base,const char *name,uint32_t enabled,uint32_t count,const uint8_t *root) {
    char file[4096]; uint8_t wire[40];
    path(f->dir,sizeof f->dir,base,name); folder(f->dir);
    f->policy.enabled=enabled; f->policy.leaf_count=count; memcpy(f->policy.root,root,32); f->count=0;
    le32(wire,enabled); le32(wire+4,count); memcpy(wire+8,root,32);
    path(file,sizeof file,f->dir,"policy.bin"); write_bytes(file,wire,40);
    path(file,sizeof file,f->dir,"manifest.json"); f->manifest=open_out(file);
    fputs("{\n  \"policy_hex\": \"",f->manifest); hex(f->manifest,wire,40);
    fputs("\",\n  \"policy_file\": \"policy.bin\",\n  \"cases\": [\n",f->manifest);
    require(sizeof f->policy==40,"policy size");
}
static void fixture(Fixture *f,const char *name,const uint8_t *p,size_t n,int expected) {
    char file[4096],filename[128]; int len=snprintf(filename,sizeof filename,"%s.bin",name);
    if(len<0||(size_t)len>=sizeof filename) exit(1);
    path(file,sizeof file,f->dir,filename); write_bytes(file,p,n);
    fprintf(f->manifest,"%s    {\n      \"name\": \"%s\",\n      \"file\": \"%s\",\n      \"action\": %d\n    }",f->count?",\n":"",name,filename,expected);
    ++f->count; ++packets;
    require(kspike_decide(p,p+n,&f->policy,&scratch)==expected,"packet fixture"); ++parsed;
}
static void end_fixture(Fixture *f) { fputs("\n  ]\n}\n",f->manifest); close_out(f->manifest); }
static void fixtures(const char *base) {
    folder(base); memset(&scratch,0xa5,sizeof scratch);
    Fixture f; Digest root; uint8_t body[MAX_PACKET], p[MAX_PACKET], baseline[MAX_PACKET], changed[MAX_PACKET], tagged[MAX_PACKET]; char name[96];
    reference_root(13,root); begin_fixture(&f,base,".",1,13,root);
    for(unsigned i=0;i<13;++i) {
        MmrProof proof=proof_at(13,i); size_t n=payload(body,&proof,records[i]);
        snprintf(name,sizeof name,"valid-%02u",i); size_t pn=frame(p,body,n,0,0x88b5); fixture(&f,name,p,pn,KSPIKE_PASS);
    }
    MmrProof proof=proof_at(13,0); size_t n=payload(body,&proof,records[0]);
    size_t bn=frame(baseline,body,n,0,0x88b5), pn;
    pn=frame(p,body,n,1,0x88b5); fixture(&f,"valid-one-vlan",p,pn,2);
    pn=frame(tagged,body,n,2,0x88b5); fixture(&f,"valid-two-vlans",tagged,pn,2);
    pn=frame(p,body,n,3,0x88b5); fixture(&f,"reject-third-vlan",p,pn,1);
    pn=frame(p,zero,0,0,0x0800); fixture(&f,"unrelated-ethernet",p,pn,2);
    memset(changed,0,46); pn=frame(p,changed,46,2,0x0806); fixture(&f,"unrelated-vlan",p,pn,2);
    memcpy(p,baseline,bn); memset(p+bn,0,32);
    fixture(&f,"trailing-byte",p,bn+1,1); fixture(&f,"trailing-digest",p,bn+32,1);
    for(size_t i=0;i<bn;++i) { snprintf(name,sizeof name,"truncate-%03zu",i); fixture(&f,name,baseline,i,1); }
    for(unsigned i=14;i<22;++i) { snprintf(name,sizeof name,"truncate-vlan-%02u",i); fixture(&f,name,tagged,i,1); }
    for(unsigned i=0;i<52;++i) if(i<8||i>=16) {
        memcpy(changed,body,n); changed[i]^=1; pn=frame(p,changed,n,0,0x88b5);
        snprintf(name,sizeof name,"changed-header-record-%02u",i); fixture(&f,name,p,pn,1);
    }
    const uint32_t v32[][2]={{8,0},{8,14},{8,65536},{8,UINT32_MAX},{12,13},{12,UINT32_MAX}};
    for(unsigned i=0;i<sizeof v32/sizeof v32[0];++i) {
        memcpy(changed,body,n); be32(changed+v32[i][0],v32[i][1]); pn=frame(p,changed,n,0,0x88b5);
        snprintf(name,sizeof name,"invalid-u32-%" PRIu32 "-%" PRIu32,v32[i][0],v32[i][1]); fixture(&f,name,p,pn,1);
    }
    const unsigned v8[][2]={{16,255},{17,16},{17,255},{18,0},{18,17},{18,255}};
    for(unsigned i=0;i<sizeof v8/sizeof v8[0];++i) {
        memcpy(changed,body,n); changed[v8[i][0]]=(uint8_t)v8[i][1]; pn=frame(p,changed,n,0,0x88b5);
        snprintf(name,sizeof name,"invalid-u8-%u-%u",v8[i][0],v8[i][1]); fixture(&f,name,p,pn,1);
    }
    for(size_t i=52;i<n;i+=32) {
        memcpy(changed,body,n); changed[i]^=1; pn=frame(p,changed,n,0,0x88b5);
        snprintf(name,sizeof name,"changed-proof-digest-%zu",(i-52)/32); fixture(&f,name,p,pn,1);
        memset(changed+i,0,32); pn=frame(p,changed,n,0,0x88b5);
        snprintf(name,sizeof name,"zero-proof-digest-%zu",(i-52)/32); fixture(&f,name,p,pn,1);
    }
    end_fixture(&f);
    const char *labels[]={"disabled","bad-root","invalid-enabled","empty-policy"};
    for(unsigned i=0;i<4;++i) {
        Digest value; memcpy(value,root,32); if(i==1) value[0]^=1; if(i==3) memset(value,0,32);
        begin_fixture(&f,base,labels[i],i==1?1:i==2?2:0,i==3?0:13,value);
        fixture(&f,"protocol-rejected",baseline,bn,1); pn=frame(p,zero,0,0,0x0806); fixture(&f,"unrelated-passes",p,pn,2); end_fixture(&f);
    }
    reference_root(MMR_MAX_LEAVES,root); begin_fixture(&f,base,"maximum",1,MMR_MAX_LEAVES,root);
    Digest peaks[MMR_HEIGHTS]; uint32_t offsets[MMR_HEIGHTS]; unsigned heights[MMR_HEIGHTS];
    unsigned count=mountains(MMR_MAX_LEAVES,peaks,offsets,heights);
    for(unsigned j=0;j<count;++j) {
        unsigned first=offsets[j],last=first+(1u<<heights[j])-1u;
        for(unsigned i=0;i<(first==last?1u:2u);++i) {
            unsigned index=i?last:first; proof=proof_at(MMR_MAX_LEAVES,index); n=payload(body,&proof,records[index]); pn=frame(p,body,n,0,0x88b5);
            snprintf(name,sizeof name,"valid-%05u",index); fixture(&f,name,p,pn,2);
        }
    }
    proof=proof_at(MMR_MAX_LEAVES,0); n=payload(body,&proof,records[0]); pn=frame(p,body,n,0,0x88b5); p[pn]=0;
    fixture(&f,"maximum-trailing-byte",p,pn+1,1); end_fixture(&f);
    reference_root(13,root); KSpikePolicy policy={1,13,{0}}; memcpy(policy.root,root,32);
    for(unsigned i=0;i<13;++i) {
        proof=proof_at(13,i); n=payload(body,&proof,records[i]); pn=frame(p,body,n,0,0x88b5);
        require(kspike_decide(p,p+pn,&policy,&scratch)==2,"scratch reuse"); ++parsed;
    }
}
int main(int argc,char **argv) {
    if(argc!=2) { fprintf(stderr,"usage: %s FIXTURE_DIRECTORY\n",argv[0]); return 2; }
    build_reference(); oracle(); fixtures(argv[1]); Digest root; reference_root(MMR_MAX_LEAVES,root);
    printf("{\"append_operations\":%u,\"checks_passed\":%u,\"root_counts_compared\":%u,\"sha256_lengths_compared\":66,\"valid_proofs_accepted\":%u,\"invalid_proofs_rejected\":%u,\"packet_fixtures\":%u,\"parser_cases_checked\":%u,\"maximum_root_hex\":\"",MMR_MAX_LEAVES,checks,compared,accepted,rejected,packets,parsed);
    hex(stdout,root,32); puts("\"}"); return 0;
}
