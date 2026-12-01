#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_IMAGES 128u
#define MAX_SIDE 64u
typedef struct { char name[64]; unsigned w,h; unsigned char pixels[MAX_SIDE*MAX_SIDE]; } Image;
typedef struct { unsigned map[128], palette[128], colors, count; Image images[MAX_IMAGES]; } Art;
static Art art;
static int decimal(const char *s, unsigned limit, unsigned *out) {
    unsigned v=0;
    if (!*s) return 0;
    for (;*s;++s) {
        if (*s<'0'||*s>'9') return 0;
        unsigned d=(unsigned)(*s-'0');
        if (d>limit || v>(limit-d)/10u) return 0;
        v=v*10u+d;
    }
    *out=v; return 1;
}
static int identifier(const char *s) {
    if (*s<'a'||*s>'z'||strlen(s)>=sizeof art.images[0].name) return 0;
    for (++s;*s;++s) if (!(*s>='a'&&*s<='z')&&!(*s>='0'&&*s<='9')&&*s!='_') return 0;
    return 1;
}
static int parse(FILE *in, Art *a) {
    char line[1024]; unsigned row=0,number=0;
    Image *im=NULL;
    memset(a,0,sizeof *a); a->colors=1;
    for (;;) {
        size_t n=0; int c;
        while ((c=fgetc(in))!=EOF && c!='\n') {
            if (c==0||c>=128||n==sizeof line-1) goto bad;
            line[n++]=(char)c;
        }
        if (c==EOF && !n) break;
        ++number;
        if (n && line[n-1]=='\r') --n;
        line[n]='\0';
        if (im) {
            if (n!=im->w) goto bad;
            for (unsigned i=0;i<im->w;++i) {
                unsigned c=(unsigned char)line[i];
                if (c!='.'&&!a->map[c]) goto bad;
                im->pixels[row*im->w+i]=(unsigned char)a->map[c];
            }
            if (++row==im->h) { im=NULL; ++a->count; }
            continue;
        }
        if (line[0]=='#') continue;
        char *word[6]; unsigned count=0;
        for (char *s=strtok(line," \t\v\f");s;s=strtok(NULL," \t\v\f")) {
            if (count==6) goto bad;
            word[count++]=s;
        }
        if (!count) continue;
        if (count==5&&!strcmp(word[0],"color")) {
            unsigned char c=(unsigned char)word[1][0];
            unsigned r,g,b;
            if (strlen(word[1])!=1||c=='.'||a->map[c]||a->colors>=128||
                !decimal(word[2],255,&r)||!decimal(word[3],255,&g)||!decimal(word[4],255,&b)) goto bad;
            a->map[c]=a->colors;
            a->palette[a->colors++]=0xff000000u|(b<<16)|(g<<8)|r;
        } else if (count==4&&!strcmp(word[0],"image")) {
            unsigned w,h;
            if (a->count==MAX_IMAGES||!identifier(word[1])||!decimal(word[2],64,&w)||!w||
                !decimal(word[3],64,&h)||!h) goto bad;
            for (unsigned i=0;i<a->count;++i) if (!strcmp(a->images[i].name,word[1])) goto bad;
            im=&a->images[a->count]; strcpy(im->name,word[1]); im->w=w; im->h=h; row=0;
        } else goto bad;
    }
    if (ferror(in)||im||!a->count) goto bad;
    return 1;
bad:
    fprintf(stderr,"invalid icon source at line %u\n",number);
    return 0;
}
static int render(FILE *out,const Art *a) {
    fprintf(out,"/* Generated from icons.txt by generate_icons.c. */\n#ifndef HADEED_ICONS_H\n#define HADEED_ICONS_H\n\nstruct pixel_icon { unsigned char width, height; const unsigned char *pixel; };\n\n/* ABGR; entry 0 is transparent. */\nstatic const unsigned int icon_palette[%u] = {\n    ",a->colors);
    for (unsigned i=0;i<a->colors;++i) fprintf(out,"%s0x%08xU",i?", ":"",a->palette[i]);
    fputs("\n};\n",out);
    for (unsigned i=0;i<a->count;++i) {
        const Image *im=&a->images[i];
        fprintf(out,"\nstatic const unsigned char icon_%s_pixels[%u] = {\n",im->name,im->w*im->h);
        for (unsigned y=0;y<im->h;++y) {
            fputs("    ",out);
            for (unsigned x=0;x<im->w;++x) fprintf(out,"%s%u",x?",":"",im->pixels[y*im->w+x]);
            fputs(",\n",out);
        }
        fprintf(out,"};\nstatic const struct pixel_icon icon_%s = {%u, %u, icon_%s_pixels};\n",im->name,im->w,im->h,im->name);
    }
    fputs("\n#endif\n",out);
    return !ferror(out);
}
static const Image *find(const Art *a,const char *name) {
    for(unsigned i=0;i<a->count;++i) if(!strcmp(a->images[i].name,name)) return &a->images[i];
    return NULL;
}
static int from_string(const char *s) {
    FILE *f=tmpfile(); if(!f) return -1;
    if(fputs(s,f)==EOF||fseek(f,0,SEEK_SET)) { fclose(f); return -1; }
    int rc=parse(f,&art); fclose(f); return rc;
}
static int test(const char *path) {
    FILE *f=fopen(path,"r"); if(!f) return 1;
    int ok=parse(f,&art); fclose(f); if(!ok) return 1;
    unsigned images=art.count;
    const char *names[]={"anvil16","anvil32","memory16","memory32","close16","close32"};
    for(unsigned i=0;i<6;++i) {
        const Image *im=find(&art,names[i]); unsigned side=i%2?32u:16u;
        if(!im||im->w!=side||im->h!=side) return 1;
    }
    const Image *cursor=find(&art,"cursor");
    if(!cursor||cursor->w!=16||cursor->h!=24||
        art.palette[cursor->pixels[10*16+1]]!=0xff20140au||
        art.palette[cursor->pixels[7*16+3]]!=0xfffffbf7u) return 1;
    if(from_string("color K 1 2 3\nimage dot 2 1\nK.\n")!=1) return 1;
    f=tmpfile(); if(!f) return 1;
    char buf[2048]; size_t n=0;
    ok=render(f,&art)&&fseek(f,0,SEEK_SET)==0;
    if(ok) n=fread(buf,1,sizeof buf-1,f);
    buf[n]='\0'; fclose(f);
    if(!ok||!strstr(buf,"0xff030201U")||!strstr(buf,"{2, 1, icon_dot_pixels}")||!strstr(buf,"1,0,")) return 1;
    static const char *bad[]={
      "", "color K 1 2 3\n", "color K 1 2 3\nimage a 2 2\nKK\n",
      "color K 1 2 3\nimage a 2 1\nK\n","color K 1 2 3\nimage a 2 1\nKKK\n",
      "color K 1 2 3\nimage a 1 1\nZ\n","color K 1 2 256\nimage a 1 1\nK\n",
      "color . 1 2 3\nimage a 1 1\n.\n","color K 1 2 3\ncolor K 1 2 3\nimage a 1 1\nK\n",
      "image a 0 1\n","image a 65 1\n","image A 1 1\n.\n",
      "image a 1 1\n.\nimage a 1 1\n.\n","paint a\n"};
    for(size_t i=0;i<sizeof bad/sizeof *bad;++i) if(from_string(bad[i])!=0) return 1;
    f=tmpfile(); if(!f) return 1;
    static const char nul[]="image a 1 1\n.\0hidden\n";
    ok=fwrite(nul,1,sizeof nul-1,f)==sizeof nul-1&&fseek(f,0,SEEK_SET)==0;
    if(!ok||parse(f,&art)!=0) { fclose(f); return 1; }
    fclose(f);
    printf("ICON_SOURCE_TEST=PASS images=%u rejected=%zu\n",images,sizeof bad/sizeof *bad+1);
    return 0;
}
int main(int argc,char **argv) {
    if(argc!=3) { fprintf(stderr,"usage: %s SOURCE OUTPUT | --test SOURCE\n",argv[0]); return 2; }
    if(!strcmp(argv[1],"--test")) return test(argv[2]);
    FILE *in=fopen(argv[1],"r"); if(!in) { perror(argv[1]); return 1; }
    int ok=parse(in,&art); fclose(in); if(!ok) return 1;
    FILE *out=fopen(argv[2],"w"); if(!out) { perror(argv[2]); return 1; }
    ok=render(out,&art); if(fclose(out)) ok=0;
    if(!ok) { remove(argv[2]); return 1; }
    return 0;
}
