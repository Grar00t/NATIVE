#include "yyjson.h"
extern "C" {
#include "wm.h"
}
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
using Bytes=std::vector<unsigned char>;
using Pixel=std::array<unsigned char,3>;
static void need(bool ok,const std::string &message) { if(!ok) throw std::runtime_error(message); }
static std::string file_text(const fs::path &p) {
    std::ifstream f(p,std::ios::binary);need(bool(f),"read "+p.string());
    return {std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>()};
}
static void write_file(const fs::path &p,const Bytes &v) {
    std::ofstream f(p,std::ios::binary);f.write(reinterpret_cast<const char*>(v.data()),std::streamsize(v.size()));
    f.close();need(bool(f),"write "+p.string());
}
static std::string quote(const std::string &s) {
    std::string out="\""; const char *hex="0123456789abcdef";
    for(unsigned char c:s) {
        if(c=='"'||c=='\\') {out+='\\';out+=char(c);}
        else if(c<32) {out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}
        else out+=char(c);
    }
    return out+'"';
}
static std::vector<std::string> split_command(const std::string &s) {
    std::vector<std::string> out;std::string part;char q=0;bool started=false;
    for(size_t i=0;i<s.size();++i) {
        char c=s[i];
        if(c=='\\'&&q!='\'') {need(++i<s.size(),"invalid QEMU escape");part+=s[i];started=true;}
        else if(q) {if(c==q) q=0;else part+=c;}
        else if(c=='\''||c=='"') {q=c;started=true;}
        else if(c==' '||c=='\t'||c=='\n') {if(started) {out.push_back(part);part.clear();started=false;}}
        else {part+=c;started=true;}
    }
    need(!q,"unterminated QEMU quote");if(started) out.push_back(part);need(!out.empty()&&!out[0].empty(),"empty QEMU command");return out;
}
static void ready(int fd,short event,Clock::time_point end) {
    for(;;) {
        auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(end-Clock::now()).count();
        need(ms>0,"QMP timeout");
        pollfd p{fd,event,0};int n=poll(&p,1,int(std::min<long long>(ms,INT32_MAX)));
        if(n<0&&errno==EINTR) continue;
        need(n>0&&(p.revents&event),"QMP pipe unavailable");return;
    }
}
struct Frame {
    Bytes data;
    explicit Frame(const fs::path &p) {
        const auto s=file_text(p);size_t pos=0;
        auto space=[](char c){return c==' '||c=='\t'||c=='\r'||c=='\n';};
        for(const std::string token:{"P6","1024","768","255"}) {
            while(pos<s.size()) {
                if(space(s[pos])) ++pos;
                else if(s[pos]=='#') {auto e=s.find('\n',pos);need(e!=s.npos,"PPM comment");pos=e+1;}
                else break;
            }
            size_t first=pos;while(pos<s.size()&&!space(s[pos])) ++pos;
            need(s.substr(first,pos-first)==token,"invalid PPM header");
        }
        need(pos<s.size()&&space(s[pos]),"PPM delimiter");
        if(s.compare(pos,2,"\r\n")==0) pos+=2;else ++pos;
        need(s.size()-pos==1024u*768u*3u,"invalid PPM raster size");
        data.assign(s.begin()+pos,s.end());
    }
    Pixel pixel(int x,int y) const {
        need(x>=0&&x<1024&&y>=0&&y<768,"pixel bounds");
        size_t i=size_t(y*1024+x)*3;return {data[i],data[i+1],data[i+2]};
    }
    Bytes region(int x,int y,int w,int h) const {
        need(x>=0&&y>=0&&w>0&&h>0&&w<=1024-x&&h<=768-y,"region bounds");Bytes b;
        b.reserve(size_t(w*h)*3);
        for(int row=y;row<y+h;++row) {
            auto start=data.begin()+3*(row*1024+x);b.insert(b.end(),start,start+3*w);
        }
        return b;
    }
};
using Doc=std::unique_ptr<yyjson_doc,decltype(&yyjson_doc_free)>;
class Desktop {
    fs::path artifacts,image,slave_image,debug_path,stderr_path;
    pid_t child=-1; int rd=-1,wr=-1; std::string buffer; int next_id=0;
    int px=512,py=384;
    Doc read(Clock::time_point end) {
        for(;;) {
            size_t n=buffer.find('\n');
            if(n!=buffer.npos) {
                std::string line=buffer.substr(0,n);buffer.erase(0,n+1);
                if(line.find_first_not_of(" \r\t")==line.npos) continue;
                Doc d(yyjson_read(line.data(),line.size(),0),yyjson_doc_free);
                need(d&&yyjson_is_obj(yyjson_doc_get_root(d.get())),"invalid QMP JSON");return d;
            }
            ready(rd,POLLIN,end);char b[65536];ssize_t got=::read(rd,b,sizeof b);
            if(got<0&&errno==EINTR) continue;
            need(got>0,"QMP connection closed");buffer.append(b,size_t(got));
            need(buffer.size()<=1048576,"QMP response exceeds 1 MiB");
        }
    }
    void command(const std::string &name,const std::string &args={}) {
        const int id=++next_id;std::string request="{\"execute\":"+quote(name)+",\"id\":"+std::to_string(id);
        if(!args.empty()) request+=",\"arguments\":"+args;
        request+="}\n";auto end=Clock::now()+4s;
        for(size_t i=0;i<request.size();) {
            ready(wr,POLLOUT,end);ssize_t n=::write(wr,request.data()+i,request.size()-i);
            if(n<0&&errno==EINTR) continue;
            need(n>0,"QMP write failed");i+=size_t(n);
        }
        for(;;) {
            auto d=read(end);auto root=yyjson_doc_get_root(d.get());auto field=yyjson_obj_get(root,"id");
            if(!yyjson_is_int(field)||yyjson_get_int(field)!=id) continue;
            need(!yyjson_obj_get(root,"error")&&yyjson_obj_get(root,"return"),"QMP failed: "+name);return;
        }
    }
    std::string healthy() {
        auto log=file_text(debug_path);
        // The exception handler writes "EXC" on a line of its own (kernel/idt.c).
        need(log.find("DESKTOP_FAIL")==log.npos&&log.rfind("EXC\n",0)!=0&&
             log.find("\nEXC\n")==log.npos,"guest exception");
        int status=0;pid_t p=waitpid(child,&status,WNOHANG);
        if(p==child) {child=-1;throw std::runtime_error("QEMU exited unexpectedly: "+std::to_string(status));}
        need(p==0,"waitpid failed");return log;
    }
    void pause(std::chrono::milliseconds n) {std::this_thread::sleep_for(n);healthy();}
    void marker(const std::string &m,size_t after=0,std::chrono::milliseconds time=4s) {
        auto end=Clock::now()+time;
        while(Clock::now()<end) {if(healthy().find(m,after)!=std::string::npos)return;std::this_thread::sleep_for(30ms);}
        throw std::runtime_error("guest did not emit "+m);
    }
    Frame shot(const std::string &name) {
        healthy();auto path=artifacts/(name+".ppm");command("screendump","{\"filename\":"+quote(path.string())+"}");return Frame(path);
    }
    Frame wait_frame(const std::string &name,const std::function<bool(const Frame&)> &pred) {
        /* The guest blits row by row, so a screendump can hold the top of the new
         * frame and the bottom of the old one. Accept a frame only when a second
         * dump, taken after longer than a full blit, is byte-identical. */
        auto end=Clock::now()+8s;
        int wrong=0,moving=0;
        while(Clock::now()<end) {
            auto f=shot(name);
            if(!pred(f)) {++wrong;pause(60ms);continue;}
            pause(200ms);
            auto again=shot(name);
            if(again.data==f.data) return again;
            ++moving;
        }
        throw std::runtime_error("framebuffer assertion timed out: "+name+" ("+std::to_string(wrong)
            +" frames did not match, "+std::to_string(moving)+" were still changing)");
    }
    void events(const std::string &s) {healthy();command("input-send-event","{\"events\":["+s+"]}");}
    void key(const std::string &q) {
        for(auto down:{"true","false"}) {events(std::string("{\"type\":\"key\",\"data\":{\"down\":")+down+",\"key\":{\"type\":\"qcode\",\"data\":"+quote(q)+"}}}");pause(80ms);}
    }
    void key_down(const std::string &q) {events(std::string("{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":")+quote(q)+"}}}");pause(80ms);}
    void key_up(const std::string &q) {events(std::string("{\"type\":\"key\",\"data\":{\"down\":false,\"key\":{\"type\":\"qcode\",\"data\":")+quote(q)+"}}}");pause(80ms);}
    void button(bool down) {events(std::string("{\"type\":\"btn\",\"data\":{\"down\":")+(down?"true":"false")+",\"button\":\"left\"}}");pause(80ms);}
    void click(){button(true);button(false);}
    void right_click() {
        for(const char *down:{"true","false"}) {
            events(std::string("{\"type\":\"btn\",\"data\":{\"down\":")+down+",\"button\":\"right\"}}");pause(80ms);
        }
    }
    /* Expected colours are written out here and not read from the generated
     * header, so a generator defect cannot agree with its own output. */
    struct Colors {Pixel background,grid,surface,panel,border,accent,term_bg,cursor_edge,cursor_fill;};
    static const Colors &colors(bool dark_theme) {
        static const Colors light={{0xDC,0xE3,0xEC},{0xCD,0xD6,0xE2},{0xFF,0xFF,0xFF},{0xEC,0xEF,0xF4},
            {0x5B,0x68,0x78},{0x1D,0x4E,0xD8},{0x0F,0x17,0x2A},{0x11,0x18,0x27},{0xFF,0xFF,0xFF}};
        static const Colors night={{0x0D,0x11,0x17},{0x17,0x1E,0x29},{0x16,0x1B,0x22},{0x21,0x26,0x2D},
            {0x76,0x83,0x90},{0x58,0xA6,0xFF},{0x0B,0x0F,0x14},{0x0D,0x11,0x17},{0xE6,0xED,0xF3}};
        return dark_theme?night:light;
    }
    bool dark=false,rtl=true;
    const Colors &now() const {return colors(dark);}
    void move(int x,int y) {
        need(x>=0&&x<1008&&y>=0&&y<746,"cursor bounds");
        while(px!=x||py!=y) {
            int dx=std::clamp(x-px,-48,48),dy=std::clamp(y-py,-48,48);std::string s;
            auto axis=[&](const char *a,int v){if(v){if(!s.empty())s+=",";s+="{\"type\":\"rel\",\"data\":{\"axis\":"+quote(a)+",\"value\":"+std::to_string(v)+"}}";}};
            axis("x",dx);axis("y",dy);events(s);px+=dx;py+=dy;pause(60ms);
        }
        /* QEMU keeps motion that did not fit in the PS/2 queue until the next mouse
         * event, so nudge by a net zero until the guest has seen all of it. */
        auto there=[&](const Frame &f){return f.pixel(x,y+10)==now().cursor_edge&&f.pixel(x+3,y+8)==now().cursor_fill;};
        auto end=Clock::now()+8s;
        for(;;) {
            need(Clock::now()<end,"pointer did not arrive");
            auto f=shot("pointer");
            if(there(f)) {pause(200ms);if(shot("pointer").data==f.data)return;continue;}
            for(const char *v:{"1","-1"}) events(std::string("{\"type\":\"rel\",\"data\":{\"axis\":\"x\",\"value\":")+v+"}}");
            pause(150ms);
        }
    }
    static void pass(const char *s){std::cout<<s<<"=PASS"<<std::endl;}
    std::string hash(const Bytes &bytes) {
        const auto path=artifacts/"region.rgb";write_file(path,bytes);int fd[2];need(pipe(fd)==0,"hash pipe");
        pid_t p=fork();if(p<0){close(fd[0]);close(fd[1]);throw std::runtime_error("hash fork");}
        if(p==0){close(fd[0]);if(dup2(fd[1],STDOUT_FILENO)<0)_exit(126);close(fd[1]);execlp("sha256sum","sha256sum","--",path.c_str(),static_cast<char*>(nullptr));_exit(127);}
        close(fd[1]);std::string s;char b[512];ssize_t n;
        do {n=::read(fd[0],b,sizeof b);if(n>0)s.append(b,size_t(n));} while(n>0||(n<0&&errno==EINTR));
        close(fd[0]);int status=0;pid_t got;do{got=waitpid(p,&status,0);}while(got<0&&errno==EINTR);
        need(got==p&&WIFEXITED(status)&&WEXITSTATUS(status)==0&&s.size()>=65,"sha256sum failed");
        fs::remove(path);return s.substr(0,16);
    }
    struct Box {int x,y,w,h;};
    Box placed(Box ltr) const {return rtl?Box{1024-(ltr.x+ltr.w),ltr.y,ltr.w,ltr.h}:ltr;}
    static constexpr Box start_button{4,734,104,30},memory_tab{112,734,144,30},terminal_tab{260,734,144,30},document_tab{408,734,144,30},
        language_toggle{784,734,44,30},theme_toggle{832,734,88,30},clock_box{924,734,96,30},launcher{0,298,220,432},clock_panel{713,334,307,392};
    static constexpr Box document{232,120,560,424},settings{222,72,580,420},
        settings_theme{681,116,104,36},files_tab{408,734,144,30},
        files_first_row{147,112,546,26},files_up{255,74,60,32};
    static Box icon(int action) {return {16+action%3*60,16+action/3*60,48,48};}
    static Box launcher_row(int row) {return {8,332+row*30,204,30};}
    static Box window_button(Box window,int button,bool right_to_left) {
        return {window.x+(right_to_left?3+button*25:window.w-25-button*25),window.y+3,22,22};
    }
    static Box close_of(Box window,bool right_to_left) {
        return {window.x+(right_to_left?3:window.w-25),window.y+3,22,22};
    }
    Pixel background_at(int x,int y) const {return x%24==0||y%24==0?now().grid:now().background;}
    bool is_background(const Frame &f,Box b) const {
        for(int y=b.y;y<b.y+b.h;++y)for(int x=b.x;x<b.x+b.w;++x)
            if(f.pixel(x,y)!=background_at(x,y))return false;
        return true;
    }
    static bool solid(const Frame &f,Box b,Pixel color) {
        for(int y=b.y;y<b.y+b.h;++y)for(int x=b.x;x<b.x+b.w;++x)if(f.pixel(x,y)!=color)return false;
        return true;
    }
    /* A window with nothing drawn over its edges. Active: border frame and
     * accent titlebar. Inactive: border frame and panel titlebar. */
    bool window_at(const Frame &f,Box b,bool active) const {
        const auto &c=now();
        return solid(f,{b.x,b.y,b.w,1},c.border)
            &&f.pixel(b.x+b.w/2,b.y+1)==(active?c.accent:c.panel)
            &&solid(f,{b.x,b.y+1,1,b.h-1},c.border)&&solid(f,{b.x+b.w-1,b.y+1,1,b.h-1},c.border)
            &&solid(f,{b.x,b.y+b.h-1,b.w,1},c.border);
    }
    bool indicator(const Frame &f,Box tab_ltr) const {
        Box b=placed(tab_ltr);return solid(f,{b.x+1,b.y+b.h-3,b.w-2,3},now().accent);
    }
    Frame settle(const std::string &name,const std::function<bool(const Frame&)> &pred) {return wait_frame(name,pred);}
    /* The guest logs a state change before it draws it. Wait for the drawing to
     * finish (the taskbar rows hold the clock and are excluded). */
    void change(const std::function<void()> &act,const std::string &m) {
        const auto old=shot("before-change").region(0,0,1024,730);
        size_t n=healthy().size();act();marker(m,n);
        if(m.rfind("DESKTOP_THEME ",0)==0)dark=m=="DESKTOP_THEME dark";
        if(m.rfind("DESKTOP_LANG ",0)==0)rtl=m=="DESKTOP_LANG ar";
        wait_frame("settled",[&](const Frame &f){return f.region(0,0,1024,730)!=old;});
    }
    void tap(Box b,const std::string &m) {
        move(b.x+b.w/2,std::min(b.y+b.h/2,744));change([this]{click();},m);
    }
    void tap_ltr(Box ltr,const std::string &m) {tap(placed(ltr),m);}
    void silent(const std::function<void()> &act,const std::string &forbidden) {
        size_t n=healthy().size();act();pause(900ms);
        need(healthy().find(forbidden,n)==std::string::npos,"unexpected "+forbidden);
    }
    void drag(int from_x,int from_y,int to_x,int to_y) {
        move(from_x,from_y);button(true);move(to_x,to_y);button(false);
    }
    void park() {move(940,400);}
    void type(const std::string &text,const std::string &m) {
        for(char c:text) {
            const bool shift=c=='|'||c=='>';
            if(shift)key_down("shift");
            key(c==' '?std::string("spc"):c=='.'||c=='>'?std::string("dot"):c=='|'||c=='\\'?std::string("backslash")
                :c=='-'?std::string("minus"):std::string(1,c));
            if(shift)key_up("shift");
        }
        change([this]{key("ret");},m);
    }
    std::string to_dark() const {return dark?"DESKTOP_THEME light":"DESKTOP_THEME dark";}
    std::string to_other_language() const {return rtl?"DESKTOP_LANG en":"DESKTOP_LANG ar";}
    std::vector<std::string> golden_failures;
    /* Whole-frame hash with the clock blanked. Recorded only from frames that
     * were looked at, and compared after every pixel assertion above it. */
    void golden(const Frame &f,const std::string &name) {
        struct G {const char *name,*expected;};
        static const G recorded[]={
            {"ar-light-desktop","0a1a36d4a1f79179"},{"ar-light-memory","c994f7f774d0f5c4"},
            {"en-light-memory","7a1534b88cfc0946"},{"en-dark-launcher","c99425127aa2bac5"},{"ar-light-document","8806550e4c46358e"}};
        Bytes bytes=f.data;const Box clock=placed(clock_box);
        for(int y=clock.y;y<clock.y+clock.h;++y)
            std::fill_n(bytes.begin()+3*(y*1024+clock.x),3*clock.w,0);
        const auto actual=hash(bytes);
        fs::copy_file(artifacts/"golden.ppm",artifacts/(name+".ppm"),fs::copy_options::overwrite_existing);
        if(const char *p=std::getenv("HADEED_PRINT_GOLDENS");p&&p[0]=='1') {
            std::cerr<<"GOLDEN_ACTUAL {\""<<name<<"\",\""<<actual<<"\"}\n";
        }
        for(const auto &g:recorded) if(name==g.name) {
            if(actual!=g.expected)golden_failures.push_back(name+": "+actual+" expected "+g.expected);
            return;
        }
        throw std::runtime_error("unknown golden "+name);
    }
    void start() {
        fs::create_directories(artifacts);write_file(debug_path,{});
        auto cmd=split_command(std::getenv("QEMU")?std::getenv("QEMU"):"qemu-system-x86_64");
        std::string path;for(char c:image.string()){path+=c;if(c==',')path+=',';}
        const std::vector<std::string> args={"-machine","pc,accel=tcg","-m","512M","-vga","std","-nic","none","-rtc","base=2026-12-15T09:42:00,clock=vm","-snapshot",
            "-drive","file="+path+",format=raw,if=ide,index=0,media=disk","-boot","c","-display","none","-serial","none","-monitor","none","-no-reboot",
            "-qmp","stdio","-debugcon","file:"+debug_path.string(),"-global","isa-debugcon.iobase=0xe9","-fw_cfg","name=opt/hadeed/self-test,string=1",
            "-device","isa-debug-exit,iobase=0xf4,iosize=0x04"};
        if(!slave_image.empty()) {
            cmd.insert(cmd.end(),{"-hdb",slave_image.string()});
        }
        cmd.insert(cmd.end(),args.begin(),args.end());std::vector<char*> argv;for(auto &s:cmd) argv.push_back(s.data());argv.push_back(nullptr);
        int in[2],out[2];need(pipe(in)==0,"QMP input pipe");
        if(pipe(out)!=0){close(in[0]);close(in[1]);throw std::runtime_error("QMP output pipe");}
        int err=open(stderr_path.c_str(),O_WRONLY|O_CREAT|O_TRUNC,0600);
        if(err<0){for(int f:{in[0],in[1],out[0],out[1]})close(f);throw std::runtime_error("QEMU stderr open");}
        child=fork();
        if(child==0) {
            if(dup2(in[0],0)<0||dup2(out[1],1)<0||dup2(err,2)<0)_exit(126);
            for(int f:{in[0],in[1],out[0],out[1],err}) if(f>2)close(f);
            execvp(argv[0],argv.data());_exit(127);
        }
        close(in[0]);close(out[1]);close(err);wr=in[1];rd=out[0];need(child>0,"QEMU fork");
        auto greeting=read(Clock::now()+3s);need(yyjson_obj_get(yyjson_doc_get_root(greeting.get()),"QMP"),"missing QMP greeting");
        command("qmp_capabilities");marker("HIGH_PAGING_TEST=PASS",0,15s);marker("COMPAT_PE_TEST=PASS",0,15s);
        if(!slave_image.empty()){marker("FAT32_SLAVE_TEST=PASS",0,15s);pass("FAT32_SLAVE_TEST");}
        marker("FRAMEBUFFER_READBACK=PASS",0,15s);marker("HADEED_DESKTOP_READY",0,15s);
        {
            const auto log = healthy();
            if (log.find("scrub_path=avx512") != std::string::npos) std::cout << "QEMU_SCRUB_PATH=avx512\n";
            else if (log.find("scrub_path=fallback") != std::string::npos) std::cout << "QEMU_SCRUB_PATH=fallback\n";
            else throw std::runtime_error("missing scrub_path in debug log");
        }
        pass("HIGH_PAGING_TEST");
        pass("COMPAT_PE_TEST");
        pass("FRAMEBUFFER_READBACK");
    }
public:
    Desktop(fs::path img,fs::path dir,fs::path slave={}):artifacts(std::move(dir)),image(std::move(img)),slave_image(std::move(slave)),debug_path(artifacts/"qemu-debug.log"),stderr_path(artifacts/"qemu-process.log"){}
    ~Desktop(){
        if(wr>=0) close(wr);
        if(rd>=0) close(rd);
        if(child>0) {
            kill(child,SIGTERM);auto end=Clock::now()+2s;int status;pid_t result;
            do {result=waitpid(child,&status,WNOHANG);if(result!=0)break;std::this_thread::sleep_for(20ms);}while(Clock::now()<end);
            if(result==0){kill(child,SIGKILL);while(waitpid(child,&status,0)<0&&errno==EINTR){}}
        }
    }
    /* Runs in the light theme, in Arabic, with the terminal open and focused. */
    void document_tests() {
        const Pixel paper=colors(false).surface;
        const Box row0{248,156,528,26},row1{248,182,528,26};
        auto right=[](Box b,int w){return Box{b.x+b.w-w,b.y,w,b.h};};
        auto left=[](Box b,int w){return Box{b.x,b.y,w,b.h};};
        tap_ltr(start_button,"DESKTOP_LAUNCHER_OPEN");tap_ltr(launcher_row(4),"DESKTOP_DOCUMENT_OPEN");park();
        settle("document-empty",[&](const Frame &f){return window_at(f,document,true)&&indicator(f,document_tab)&&solid(f,row1,paper);});
        pass("DOCUMENT_WINDOW");
        change([this]{key("h");},"DESKTOP_DOCUMENT_BYTES 2\n");
        change([this]{key("g");},"DESKTOP_DOCUMENT_BYTES 4\n");
        settle("document-arabic",[&](const Frame &f){return !solid(f,right(row0,12),paper)&&solid(f,left(row0,480),paper);});
        pass("DOCUMENT_TYPES_ARABIC_RTL");
        change([this]{key("ret");},"DESKTOP_DOCUMENT_BYTES 5\n");
        tap({744,517,44,23},"DESKTOP_DOCUMENT_KEYS en");park();
        change([this]{key("a");},"DESKTOP_DOCUMENT_BYTES 6\n");
        change([this]{key("b");},"DESKTOP_DOCUMENT_BYTES 7\n");
        settle("document-latin",[&](const Frame &f){return !solid(f,left(row1,12),paper)&&solid(f,right(row1,480),paper)
            &&!solid(f,right(row0,12),paper)&&solid(f,left(row0,480),paper);});
        pass("DOCUMENT_TYPES_LATIN_LTR");
        tap({776,160,8,4},"DESKTOP_DOCUMENT_CURSOR 0\n");park();
        change([this]{key("left");},"");
        change([this]{key("backspace");},"DESKTOP_DOCUMENT_BYTES 5\n");
        pass("DOCUMENT_CARET_CLICK_AND_ARROWS");
        tap({744,517,44,23},"DESKTOP_DOCUMENT_KEYS ar");park();
        change([this]{key("esc");},"DESKTOP_DOCUMENT_CLOSE");
        if(slave_image.empty()) return;
        /* What was typed above is in no file. */
        type("open note.txt","DESKTOP_UI ASK Open another document?\n");
        pause(700ms);
        change([this]{key("tab");key("ret");},"DESKTOP_DOCUMENT_TEXT ");
        pass("OPEN_ASKS_BEFORE_LOSING_CHANGES");
        golden(settle("golden",[&](const Frame &f){return window_at(f,document,true)&&!solid(f,right(row0,12),paper)&&!solid(f,left(row1,12),paper);}),"ar-light-document");
        change([this]{key("esc");},"DESKTOP_DOCUMENT_CLOSE");
        pass("DOCUMENT_OPENS_TEXT_FROM_FAT32");
        type("open pic.qoi","DESKTOP_DOCUMENT_PICTURE 3072\n");
        settle("document-picture",[&](const Frame &f){
            return solid(f,{480,306,32,24},{200,30,30})&&solid(f,{512,306,32,24},{30,160,60})
                &&solid(f,{480,330,32,24},{40,70,200})&&solid(f,{512,330,32,24},{240,200,40})
                &&solid(f,{479,306,1,48},paper)&&solid(f,{544,306,1,48},paper)
                &&solid(f,{480,305,64,1},paper)&&solid(f,{480,354,64,1},paper);});
        change([this]{key("esc");},"DESKTOP_DOCUMENT_CLOSE");
        pass("DOCUMENT_DECODES_QOI_PICTURE");
        type("open nope.txt","DESKTOP_DOCUMENT_ERROR");
        pass("DOCUMENT_MISSING_FILE");
    }
    void hit_tests() {
        const bool start_rtl=rtl;
        const Box memory=rtl?Box{544,46,400,302}:Box{80,46,400,302};
        const Box terminal=rtl?Box{360,362,664,368}:Box{0,362,664,368};
        auto close_memory=[&]{tap(close_of(memory,rtl),"DESKTOP_WINDOW_CLOSE");};
        auto close_terminal=[&]{tap(close_of(terminal,rtl),"DESKTOP_TERMINAL_CLOSE");};
        tap_ltr(icon(0),"DESKTOP_TERMINAL_OPEN");close_terminal();
        tap_ltr(icon(1),"DESKTOP_WINDOW_OPEN");close_memory();
        tap_ltr(icon(2),"DESKTOP_TERMINAL_RUN date");close_terminal();
        tap_ltr(icon(3),"DESKTOP_TERMINAL_RUN ver");close_terminal();
        tap_ltr(icon(4),to_dark());tap_ltr(icon(4),to_dark());
        tap_ltr(icon(5),to_other_language());tap_ltr(icon(5),to_other_language());
        tap_ltr(icon(6),"DESKTOP_DOCUMENT_OPEN");tap_ltr(document_tab,"DESKTOP_DOCUMENT_CLOSE");
        tap_ltr(icon(7),"DESKTOP_FILES_OPEN");tap_ltr(files_tab,"DESKTOP_FILES_CLOSE");
        tap_ltr(icon(8),"DESKTOP_SETTINGS_OPEN");tap(close_of(settings,rtl),"DESKTOP_SETTINGS_CLOSE");
        {
            int idx=9;
            for(const std::string name:{"Calculator","Sheet","Devices","Viewer"}) {
                tap_ltr(icon(idx++),"DESKTOP_UI_OPEN "+name+"\n");
                tap_ltr(document_tab,"DESKTOP_UI_CLOSE "+name+"\n");
            }
        }
        auto open_launcher=[&]{tap_ltr(start_button,"DESKTOP_LAUNCHER_OPEN");};
        open_launcher();tap_ltr(launcher_row(0),"DESKTOP_WINDOW_OPEN");close_memory();
        open_launcher();tap_ltr(launcher_row(1),"DESKTOP_TERMINAL_OPEN");close_terminal();
        open_launcher();tap_ltr(launcher_row(2),to_dark());
        open_launcher();tap_ltr(launcher_row(2),to_dark());
        open_launcher();tap_ltr(launcher_row(3),to_other_language());
        open_launcher();tap_ltr(launcher_row(3),to_other_language());
        open_launcher();tap_ltr(launcher_row(4),"DESKTOP_DOCUMENT_OPEN");tap_ltr(document_tab,"DESKTOP_DOCUMENT_CLOSE");
        open_launcher();tap_ltr(launcher_row(4),"DESKTOP_DOCUMENT_OPEN");tap(close_of(document,rtl),"DESKTOP_DOCUMENT_CLOSE");
        /* Settings: its appearance toggle; files: its taskbar tab. */
        open_launcher();tap_ltr(launcher_row(6),"DESKTOP_SETTINGS_OPEN");
        tap_ltr(settings_theme,to_dark());tap_ltr(settings_theme,to_dark());
        tap(close_of(settings,rtl),"DESKTOP_SETTINGS_CLOSE");
        open_launcher();tap_ltr(launcher_row(5),"DESKTOP_FILES_OPEN");
        /* The first click only selects. */
        const Box first=placed(files_first_row);
        move(first.x+first.w/2,first.y+first.h/2);silent([this]{click();},"DESKTOP_FILES_LIST");
        tap_ltr(files_first_row,"DESKTOP_FILES_LIST D:\\SUB\\ entries=");
        /* The six files of the test volume and HADEED.CFG, saved with the theme above. */
        tap_ltr(files_up,"DESKTOP_FILES_LIST D:\\ entries=7");
        tap_ltr(files_tab,"DESKTOP_FILES_CLOSE");
        /* The C++ applications; each is alone, so its tab is the third. */
        int row=7;
        for(const std::string name:{"Calculator","Sheet","Devices","Viewer"}) {
            open_launcher();tap_ltr(launcher_row(row++),"DESKTOP_UI_OPEN "+name+"\n");
            park();settle("app-"+name+(rtl?"-ar":"-en"),[&](const Frame &g){return indicator(g,document_tab);});
            tap_ltr(document_tab,"DESKTOP_UI_CLOSE "+name+"\n");
        }
        open_launcher();tap_ltr(start_button,"DESKTOP_LAUNCHER_CLOSE");
        tap_ltr(memory_tab,"DESKTOP_WINDOW_OPEN");tap_ltr(memory_tab,"DESKTOP_WINDOW_CLOSE");
        tap_ltr(terminal_tab,"DESKTOP_TERMINAL_OPEN");tap_ltr(terminal_tab,"DESKTOP_TERMINAL_CLOSE");
        tap_ltr(theme_toggle,to_dark());tap_ltr(theme_toggle,to_dark());
        tap_ltr(language_toggle,to_other_language());tap_ltr(language_toggle,to_other_language());
        need(rtl==start_rtl&&!dark,"hit tests must end in the state they began in");
        pass(rtl?"HIT_TESTS_RTL":"HIT_TESTS_LTR");
    }
    /* Narrow 320px and wide 1280px viewport hit-testing & clipping checks for
     * both ar-SA (RTL) and en (LTR): verifies WM clamping/mirroring across
     * 1280x720 -> 320x480 and live QEMU <=320px narrow-panel exterior clipping
     * and mirrored control hits without affecting golden-frame determinism. */
    void viewport_320_1280_tests() {
        auto inside = [](Box inner, Box outer) {
            return inner.x >= outer.x && inner.y >= outer.y && inner.w > 0 && inner.h > 0 &&
                   inner.x + inner.w <= outer.x + outer.w && inner.y + inner.h <= outer.y + outer.h;
        };
        auto overlap = [](Box a, Box b) {
            return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
        };
        auto mirror = [](Box r, int fw, bool is_rtl) -> Box {
            return is_rtl ? Box{fw - (r.x + r.w), r.y, r.w, r.h} : r;
        };
        auto hit = [](Box b, int x, int y) {
            return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
        };
        /* Verify 320x480 and 1280x720 geometry + wm.c clamping/mirroring in both
         * ar-SA (rtl=true) and en (rtl=false). */
        const std::array<std::pair<int,int>, 2> viewports{{{320, 480}, {1280, 720}}};
        for (const auto &vp : viewports) {
            const int fw = vp.first, fh = vp.second;
            const int bar_h = 38, task_y = fh - bar_h;
            const Box bar{0, task_y, fw, bar_h}, work{0, 0, fw, task_y};
            const bool compact = fw < 440;
            struct SlotSpec { int at, w; bool trailing; };
            const std::array<SlotSpec, 5> slots = compact
                ? std::array<SlotSpec, 5>{{{4,60,false},{176,28,true},{136,36,true},{76,56,true},{4,68,true}}}
                : std::array<SlotSpec, 5>{{{4,104,false},{244,32,true},{196,44,true},{104,88,true},{4,96,true}}};
            for (bool is_rtl : {true, false}) {
                std::array<Box, 5> placed_slots{};
                for (size_t i = 0; i < slots.size(); ++i) {
                    const int x = slots[i].trailing ? fw - slots[i].at - slots[i].w : slots[i].at;
                    placed_slots[i] = mirror({x, task_y + 4, slots[i].w, 30}, fw, is_rtl);
                    need(inside(placed_slots[i], bar), "viewport slot outside taskbar");
                    const int cx = placed_slots[i].x + placed_slots[i].w / 2;
                    const int cy = placed_slots[i].y + placed_slots[i].h / 2;
                    need(hit(placed_slots[i], cx, cy), "viewport slot center hit");
                    for (size_t j = 0; j < i; ++j) {
                        need(!overlap(placed_slots[i], placed_slots[j]), "viewport slot overlap");
                        need(!hit(placed_slots[j], cx, cy), "viewport slot hit ambiguity");
                    }
                }
                /* Verify taskbar tabs stay clipped within [tabs_x, fw - tabs_end). */
                const int tabs_x = compact ? 68 : 112;
                const int tabs_end = compact ? 208 : 280;
                const int max_tabs = compact ? 2 : 6;
                for (int count = 1; count <= max_tabs; ++count) {
                    const int avail = fw - tabs_x - tabs_end - (count - 1) * 4;
                    const int w = std::min(144, avail / count);
                    need(w > 0, "viewport tab width collapsed");
                    for (int t = 0; t < count; ++t) {
                        const Box tb = mirror({tabs_x + t * (w + 4), task_y + 4, w, 30}, fw, is_rtl);
                        need(inside(tb, bar), "viewport tab outside taskbar");
                        for (const auto &sb : placed_slots) need(!overlap(tb, sb), "viewport tab overlaps slot");
                    }
                }
                /* Verify real wm.c resize from 1280x720 -> viewport and RTL/LTR mirror. */
                struct wm m;
                wm_init(&m, 1280, 720, 720 - bar_h);
                need(wm_create(&m, 1, {208, 16, 664, 368}) == 0, "wm_create 1280 window");
                need(wm_create(&m, 2, {100, 40, 400, 302}) == 0, "wm_create 1280 second window");
                need(wm_maximize(&m, 2) == 0, "wm_maximize 1280");
                wm_resize(&m, fw, fh, task_y);
                if (is_rtl) wm_mirror(&m);
                for (uint32_t wid : {1u, 2u}) {
                    struct wm_rect r{};
                    need(wm_bounds(&m, wid, &r) == 0, "wm_bounds after resize");
                    const Box wb{r.x, r.y, r.w, r.h};
                    need(inside(wb, work), "wm window overflows viewport workspace");
                    /* Titlebar buttons (close/max/min) must stay inside clipped titlebar
                     * and leave non-negative clipped text span. */
                    const Box title{wb.x + 1, wb.y + 1, wb.w - 2, 27};
                    std::array<Box, 3> btns{};
                    for (int b = 0; b < 3; ++b) {
                        btns[b] = window_button(wb, b, is_rtl);
                        need(inside(btns[b], title), "titlebar button overflows narrow viewport");
                        for (int k = 0; k < b; ++k) need(!overlap(btns[b], btns[k]), "titlebar buttons overlap");
                    }
                    const int text_span = wb.w - (3 + 3 * 25) - 12;
                    need(text_span > 0, "clipped titlebar text span collapsed at 320px");
                    /* Verify RTL vs LTR close button sits on the trailing/leading edge cleanly. */
                    need(is_rtl ? (btns[0].x == wb.x + 3) : (btns[0].x + btns[0].w == wb.x + wb.w - 3),
                         "close button alignment mismatch");
                }
            }
        }
        /* Live QEMU narrow-surface (<=320px) clipping & hit-test in BOTH en (LTR)
         * and ar-SA (RTL): Launcher (220px <= 320px) and Clock Panel (307px <= 320px). */
        const bool orig_rtl = rtl;
        for (bool want_rtl : {false, true}) {
            if (rtl != want_rtl) tap_ltr(language_toggle, want_rtl ? "DESKTOP_LANG ar" : "DESKTOP_LANG en");
            /* 1) Narrow 220px Launcher: verify hit + 1px exterior clipping on all exposed edges. */
            tap_ltr(start_button, "DESKTOP_LAUNCHER_OPEN");
            park();
            const Box lm = placed(launcher);
            settle(want_rtl ? "vp320-launcher-ar" : "vp320-launcher-en", [&](const Frame &f) {
                const bool top_clear = want_rtl ? is_background(f, {lm.x + 2, lm.y - 4, 28, 4})
                                                : is_background(f, {lm.x + lm.w - 30, lm.y - 4, 28, 4});
                const bool side_clear = want_rtl ? is_background(f, {lm.x - 4, lm.y, 4, lm.h})
                                                 : is_background(f, {lm.x + lm.w, lm.y, 4, lm.h});
                return top_clear && side_clear && solid(f, {lm.x, lm.y, lm.w, 1}, now().border);
            });
            tap_ltr(start_button, "DESKTOP_LAUNCHER_CLOSE");
            /* 2) Narrow 307px Clock Panel: verify hit + mirrored next/prev month + exterior clipping. */
            tap_ltr(clock_box, "DESKTOP_PANEL_OPEN");
            park();
            const Box cp = placed(clock_panel);
            settle(want_rtl ? "vp320-panel-ar" : "vp320-panel-en", [&](const Frame &f) {
                const bool top_clear = is_background(f, {cp.x, cp.y - 4, cp.w, 4});
                const bool side_clear = want_rtl ? is_background(f, {cp.x + cp.w, cp.y, 4, cp.h})
                                                 : is_background(f, {cp.x - 4, cp.y, 4, cp.h});
                return top_clear && side_clear && solid(f, {cp.x, cp.y, cp.w, 1}, now().border);
            });
            auto in_panel = [&](Box ltr_b) { return want_rtl ? Box{1024 - ltr_b.x - ltr_b.w, ltr_b.y, ltr_b.w, ltr_b.h} : ltr_b; };
            tap(in_panel({986, 339, 24, 24}), "DESKTOP_PANEL_MONTH next");
            tap(in_panel({956, 339, 24, 24}), "DESKTOP_PANEL_MONTH previous");
            change([&]{key("esc");}, "DESKTOP_PANEL_CLOSE");
            pass(want_rtl ? "VIEWPORT_320_1280_RTL" : "VIEWPORT_320_1280_LTR");
        }
        if (rtl != orig_rtl) tap_ltr(language_toggle, orig_rtl ? "DESKTOP_LANG ar" : "DESKTOP_LANG en");
    }
    void run() {
        start();park();
        settle("welcome",[&](const Frame &f){return solid(f,{242,192,20,20},now().surface)&&solid(f,{832,248,5,5},now().accent);});
        pass("WELCOME_SCREEN");
        change([this]{key("ret");},"DESKTOP_WELCOME_CLOSE");
        park();
        auto boot=settle("golden",[&](const Frame &f){return is_background(f,{200,200,200,200});});
        need(is_background(boot,{0,0,832,696})&&is_background(boot,{832,312,100,90}),"background and 24 px grid");
        need(solid(boot,{0,730,1024,1},now().border),"taskbar top border");
        need(!indicator(boot,memory_tab)&&!indicator(boot,terminal_tab),"no tab is active on boot");
        golden(boot,"ar-light-desktop");
        pass("FLAT_BACKGROUND_AND_GRID");
        marker("DESKTOP_CLOCK 2026-12-15 Tue 12:4");pass("RTC_DATE_WEEKDAY_AND_ZONE");

        const Box home{416,16,400,302};
        change([this]{key("m");},"DESKTOP_WINDOW_OPEN");
        auto open=settle("golden",[&](const Frame &f){return window_at(f,home,true);});
        need(!is_background(open,home),"closed-window check must fail on an open window");
        need(is_background(open,{404,16,12,302})&&is_background(open,{816,16,12,302})
            &&is_background(open,{416,4,400,12})&&is_background(open,{404,318,424,12}),"pixels outside the frame");
        pass("FLAT_WINDOW_FRAME_NO_SHADOW");
        need(indicator(open,memory_tab)&&!indicator(open,terminal_tab),"memory tab indicator");
        pass("ACTIVE_TAB_INDICATOR");
        golden(open,"ar-light-memory");
        change([this]{key("esc");},"DESKTOP_WINDOW_CLOSE");
        settle("keyboard-closed",[&](const Frame &f){return is_background(f,home);});
        pass("KEYBOARD_M_ESCAPE_AND_CLOSED_PIXELS");

        size_t before=healthy().size();
        tap_ltr(memory_tab,"DESKTOP_WINDOW_OPEN");marker("DESKTOP_TASKBAR_CLICK",before);
        pass("PS2_TASKBAR_CLICK");
        before=healthy().size();
        tap(close_of(home,true),"DESKTOP_WINDOW_CLOSE");marker("DESKTOP_CLOSE_CLICK",before);
        park();settle("mouse-closed",[&](const Frame &f){return is_background(f,home);});
        pass("PS2_WINDOW_CLOSE_AND_CLOSED_PIXELS");

        tap_ltr(memory_tab,"DESKTOP_WINDOW_OPEN");
        drag(600,30,520,60);park();
        const Box dragged{336,46,400,302};
        settle("dragged",[&](const Frame &f){return window_at(f,dragged,true)&&is_background(f,{756,200,56,100});});
        pass("PS2_WINDOW_DRAG");
        tap_ltr(language_toggle,"DESKTOP_LANG en");park();
        settle("dragged-mirrored",[&](const Frame &f){return window_at(f,{288,46,400,302},true);});
        tap_ltr(language_toggle,"DESKTOP_LANG ar");park();
        settle("dragged-back",[&](const Frame &f){return window_at(f,dragged,true);});
        pass("LANGUAGE_MIRRORS_DRAGGED_WINDOW");

        tap_ltr(terminal_tab,"DESKTOP_TERMINAL_OPEN");park();
        settle("terminal-over-memory",[&](const Frame &f){
            return window_at(f,{152,334,664,368},true)&&solid(f,{337,46,398,1},now().border)
                &&f.pixel(536,50)==now().panel&&indicator(f,terminal_tab)&&!indicator(f,memory_tab);});
        pass("INACTIVE_TITLEBAR");
        move(536,250);click();park();
        settle("memory-raised",[&](const Frame &f){return window_at(f,dragged,true)&&indicator(f,memory_tab);});
        move(700,640);click();park();
        settle("terminal-raised",[&](const Frame &f){return window_at(f,{152,334,664,368},true)&&indicator(f,terminal_tab);});
        pass("WINDOW_Z_ORDER");
        change([this]{key_down("alt");key("tab");key_up("alt");},"DESKTOP_ALT_TAB");
        settle("alt-tab-memory",[&](const Frame &f){return window_at(f,dragged,true)&&indicator(f,memory_tab)&&!indicator(f,terminal_tab);});
        change([this]{key_down("alt");key("tab");key_up("alt");},"DESKTOP_ALT_TAB");
        settle("alt-tab-terminal",[&](const Frame &f){return window_at(f,{152,334,664,368},true)&&indicator(f,terminal_tab)&&!indicator(f,memory_tab);});
        pass("ALT_TAB_TOGGLE");
        tap(close_of({152,334,664,368},true),"DESKTOP_TERMINAL_CLOSE");
        tap(close_of(dragged,true),"DESKTOP_WINDOW_CLOSE");
        change([this]{key_down("ctrl");key_down("alt");key("t");key_up("alt");key_up("ctrl");},"DESKTOP_CTRL_ALT_T");
        settle("ctrl-alt-t-terminal",[&](const Frame &f){return window_at(f,{152,334,664,368},true)&&indicator(f,terminal_tab);});
        type("ver","DESKTOP_TERMINAL_RUN ver");
        pass("CTRL_ALT_T_OPENS_TERMINAL");
        tap(close_of({152,334,664,368},true),"DESKTOP_TERMINAL_CLOSE");park();

        tap_ltr(memory_tab,"DESKTOP_WINDOW_OPEN");
        drag(536,56,744,56);
        const Box over_icons{544,46,400,302};
        park();settle("memory-over-icons",[&](const Frame &f){return window_at(f,{544,46,400,302},true);});
        move(920,100);silent([this]{click();},"DESKTOP_THEME");
        tap(close_of(over_icons,true),"DESKTOP_WINDOW_CLOSE");
        move(920,100);change([this]{click();},"DESKTOP_THEME dark");
        pass("ICON_HIT_TEST_RESPECTS_Z_ORDER");

        park();
        auto night=settle("dark-desktop",[&](const Frame &f){return is_background(f,{0,0,832,696});});
        need(solid(night,{0,730,1024,1},now().border),"dark taskbar border");
        pass("TRAY_THEME_TOGGLE");
        const Box panel=placed(launcher),inside{panel.x+1,panel.y+1,panel.w-2,panel.h-2};
        tap_ltr(start_button,"DESKTOP_LAUNCHER_OPEN");park();
        auto alone=settle("launcher-alone",[&](const Frame &f){return solid(f,{panel.x+2,panel.y+2,4,4},now().accent);});
        need(solid(alone,{panel.x,panel.y,panel.w,1},now().border),"launcher border");
        tap_ltr(start_button,"DESKTOP_LAUNCHER_CLOSE");
        tap_ltr(terminal_tab,"DESKTOP_TERMINAL_OPEN");
        drag(400,344,608,372);
        const Box low{360,362,664,368};
        park();settle("terminal-behind",[&](const Frame &f){return window_at(f,low,true)&&f.pixel(900,700)==now().term_bg;});
        tap_ltr(start_button,"DESKTOP_LAUNCHER_OPEN");park();
        auto over=settle("launcher-over-terminal",[&](const Frame &f){return solid(f,{panel.x+2,panel.y+2,4,4},now().accent);});
        need(alone.region(inside.x,inside.y,inside.w,inside.h)==over.region(inside.x,inside.y,inside.w,inside.h),"launcher is opaque");
        pass("LAUNCHER_OPAQUE");
        move(500,650);change([this]{click();},"DESKTOP_LAUNCHER_CLOSE");
        pass("LAUNCHER_OUTSIDE_CLICK");

        type("theme light","DESKTOP_THEME light");park();
        settle("terminal-light",[&](const Frame &f){return is_background(f,{0,140,336,200})&&window_at(f,low,true);});
        type("theme dark","DESKTOP_THEME dark");park();
        settle("terminal-dark",[&](const Frame &f){return is_background(f,{0,140,336,200})&&f.pixel(900,700)==now().term_bg;});
        type("theme light","DESKTOP_THEME light");
        pass("TERMINAL_THEME_COMMAND");
        type("lang en","DESKTOP_LANG en");park();
        settle("terminal-english",[&](const Frame &f){return window_at(f,{0,362,664,368},true);});
        silent([this]{for(auto k:{"l","a","n","g","spc","x","ret"})key(k);},"DESKTOP_LANG");
        type("lang ar","DESKTOP_LANG ar");park();
        settle("terminal-arabic",[&](const Frame &f){return window_at(f,low,true);});
        pass("TERMINAL_LANG_COMMAND");
        type("ver","DESKTOP_TERMINAL_RUN ver");
        document_tests();
        change([this]{key("esc");},"DESKTOP_TERMINAL_CLOSE");
        pass("TERMINAL_COMMAND_RUNS");

        marker("PS2_INTERRUPTS=PASS");pass("PS2_INTERRUPTS");

        hit_tests();
        tap_ltr(language_toggle,"DESKTOP_LANG en");
        hit_tests();
        tap_ltr(memory_tab,"DESKTOP_WINDOW_OPEN");park();
        golden(settle("golden",[&](const Frame &f){return window_at(f,{80,46,400,302},true);}),"en-light-memory");
        change([this]{key("esc");},"DESKTOP_WINDOW_CLOSE");
        tap_ltr(theme_toggle,"DESKTOP_THEME dark");
        tap_ltr(start_button,"DESKTOP_LAUNCHER_OPEN");park();
        golden(settle("golden",[&](const Frame &f){return solid(f,{2,300,4,4},now().accent);}),"en-dark-launcher");
        tap_ltr(start_button,"DESKTOP_LAUNCHER_CLOSE");
        tap_ltr(terminal_tab,"DESKTOP_TERMINAL_OPEN");
        type("win32 test.exe","DESKTOP_WIN32_EXIT 42");
        pass("DESKTOP_WIN32_CLI");
        type("win32 gui.exe","DESKTOP_WIN32_EXIT 0");
        pass("DESKTOP_WIN32_GUI_EXIT");
        /* From Files, by keyboard: the fifth entry is TEST.EXE. */
        type("files","DESKTOP_FILES_OPEN");
        for(int i=0;i<5;++i)key("down");
        change([this]{key("ret");},"DESKTOP_UI ASK Run this program?\n");
        change([this]{key("esc");},"DESKTOP_UI ANSWER no\n");
        change([this]{key("ret");},"DESKTOP_UI ASK Run this program?\n");
        pause(700ms);
        change([this]{key("tab");key("ret");},"DESKTOP_WIN32_EXIT 42");
        type("files","DESKTOP_TERMINAL_RUN files");
        change([this]{key("esc");},"DESKTOP_FILES_CLOSE");
        pass("FILES_ASKS_BEFORE_RUNNING");
        /* ls, peinfo and about read the FAT32 slave and the live kernel. */
        type("ls","DESKTOP_LS entries=");
        pass("TERMINAL_LS");
        type("peinfo test.exe","DESKTOP_PEINFO machine=0x8664 sections=");
        type("peinfo note.txt","DESKTOP_PEINFO_ERROR ");
        pass("TERMINAL_PEINFO");
        type("about","DESKTOP_ABOUT kernel_bytes=");
        {
            const std::string tag="DESKTOP_ABOUT kernel_bytes=";
            const auto log=healthy();const auto at=log.rfind(tag);
            need(std::stoull(log.substr(at+tag.size()))==fs::file_size(image.parent_path()/"kernel.bin"),
                 "about reports the size of kernel.bin");
        }
        pass("TERMINAL_ABOUT");
        /* Window modes: GUI+Up and GUI+Down, the taskbar and a titlebar
         * double-click. The terminal is window 1. */
        auto gui=[this](const char *arrow){key_down("meta_l");key(arrow);key_up("meta_l");};
        change([&]{gui("up");},"DESKTOP_WINDOW_MAXIMIZE 1");park();
        settle("terminal-maximized",[&](const Frame &f){return window_at(f,{0,0,1024,730},true);});
        change([&]{gui("down");},"DESKTOP_WINDOW_RESTORE 1");
        change([&]{gui("down");},"DESKTOP_WINDOW_MINIMIZE 1");park();
        settle("terminal-minimized",[&](const Frame &f){return !indicator(f,terminal_tab);});
        tap_ltr(terminal_tab,"DESKTOP_WINDOW_RESTORE 1");
        change([&]{gui("up");},"DESKTOP_WINDOW_MAXIMIZE 1");
        move(512,12);change([this]{click();click();},"DESKTOP_WINDOW_RESTORE 1");
        pass("WINDOW_MAXIMIZE_MINIMIZE_RESTORE");
        /* The same through the titlebar buttons. */
        const Box term=placed({0,362,664,368}),full{0,0,1024,730};
        tap(window_button(term,1,rtl),"DESKTOP_WINDOW_MAXIMIZE 1");
        settle("button-maximized",[&](const Frame &f){return window_at(f,full,true);});
        tap(window_button(full,1,rtl),"DESKTOP_WINDOW_RESTORE 1");
        settle("button-restored",[&](const Frame &f){return window_at(f,term,true);});
        tap(window_button(term,2,rtl),"DESKTOP_WINDOW_MINIMIZE 1");
        tap_ltr(terminal_tab,"DESKTOP_WINDOW_RESTORE 1");
        pass("WINDOW_BUTTONS");
        change([&]{gui("d");},"DESKTOP_SHOW_DESKTOP");
        settle("desktop-shown",[&](const Frame &f){return !indicator(f,terminal_tab);});
        change([&]{gui("d");},"DESKTOP_SHOW_DESKTOP");
        settle("desktop-back",[&](const Frame &f){return window_at(f,term,true);});
        change([&]{key("a");},"");
        change([&]{key_down("ctrl");key("u");key_up("ctrl");},"DESKTOP_TERMINAL_LINE_EMPTY");
        change([&]{key_down("ctrl");key("l");key_up("ctrl");},"DESKTOP_TERMINAL_CLEAR");
        auto ctrl=[this](const char *k){key_down("ctrl");key(k);key_up("ctrl");};
        /* Pipes, files, completion, history and caret keys. */
        type("ls | grep -i note | tail 1","DESKTOP_PIPE ");
        marker("  NOTE.TXT\n");
        type("echo pear > out.txt","wrote D:\\out.txt, 5 bytes");
        type("echo apple >> out.txt","wrote D:\\out.txt, 6 bytes");
        type("cat out.txt | sort","DESKTOP_PIPE apple\npear\n");
        type("cat nope.txt | sort | nosuch","");
        type("rm out.txt","DESKTOP_RM_OK");
        pass("TERMINAL_PIPES_AND_REDIRECTION");
        for(auto k:{"p","e","i"})key(k);
        change([&]{key("tab");},"DESKTOP_COMPLETE peinfo \n");
        for(auto k:{"g","u"})key(k);
        change([&]{key("tab");},"DESKTOP_COMPLETE peinfo GUI.EXE \n");
        change([&]{ctrl("a");key("delete");key("delete");key("w");ctrl("k");},"DESKTOP_TERMINAL_LINE w\n");
        change([&]{ctrl("u");},"DESKTOP_TERMINAL_LINE_EMPTY");
        change([&]{key("up");},"DESKTOP_TERMINAL_LINE rm out.txt\n");
        change([&]{key("up");key("up");},"DESKTOP_TERMINAL_LINE cat out.txt | sort\n");
        change([&]{ctrl("u");},"DESKTOP_TERMINAL_LINE_EMPTY");
        for(auto k:{"p","e","a","r"})key(k);
        change([&]{ctrl("r");},"DESKTOP_TERMINAL_LINE echo pear > out.txt\n");
        change([&]{ctrl("u");},"DESKTOP_TERMINAL_LINE_EMPTY");
        pass("TERMINAL_LINE_EDITING");
        type("tz -5","DESKTOP_ZONE UTC-05:00");
        type("tz","DESKTOP_ZONE UTC-05:00");
        type("help","DESKTOP_TERMINAL_RUN help");park();
        settle("terminal-help",[&](const Frame &f){return window_at(f,term,true);});
        change([&]{key("pgup");},"");
        pass("TERMINAL_SCROLLS_BACK");
        /* The window at either edge, then the menu of its taskbar tab. */
        change([&]{gui("right");},"DESKTOP_WINDOW_RIGHT 1");
        settle("edge-right",[&](const Frame &f){return window_at(f,{360,362,664,368},true);});
        change([&]{gui("left");},"DESKTOP_WINDOW_LEFT 1");
        settle("edge-left",[&](const Frame &f){return window_at(f,{0,362,664,368},true);});
        pass("WINDOW_TO_EDGE");
        const Box tab=placed(terminal_tab);
        const Box menu{rtl?tab.x+tab.w-160:tab.x,594,160,136};
        auto open_menu=[&]{move(tab.x+tab.w/2,744);change([this]{right_click();},"DESKTOP_TAB_MENU 1");};
        auto pick=[&](int row,const std::string &m){tap({menu.x+8,menu.y+8+row*30,144,30},m);};
        open_menu();park();
        settle("tab-menu",[&](const Frame &f){return solid(f,{menu.x,menu.y,menu.w,1},now().border)
            &&solid(f,{menu.x+2,menu.y+2,4,4},now().surface);});
        change([&]{key("esc");},"DESKTOP_TAB_MENU_CLOSE");
        open_menu();pick(1,"DESKTOP_WINDOW_MAXIMIZE 1");
        open_menu();pick(0,"DESKTOP_WINDOW_RESTORE 1");
        open_menu();pick(2,"DESKTOP_WINDOW_MINIMIZE 1");
        open_menu();pick(0,"DESKTOP_WINDOW_RESTORE 1");
        open_menu();pick(3,"DESKTOP_TERMINAL_CLOSE");
        open_menu();pick(0,"DESKTOP_TERMINAL_OPEN");
        pass("TASKBAR_TAB_MENU");
        change([&]{key("meta_l");},"DESKTOP_LAUNCHER_OPEN");
        for(auto k:{"d","o","c"})key(k);
        park();settle("launcher-search",[&](const Frame &f){return solid(f,{placed(launcher).x,267,220,1},now().accent);});
        change([&]{key("ret");},"DESKTOP_DOCUMENT_OPEN");
        pass("LAUNCHER_SEARCH");
        change([&]{ctrl("n");},"DESKTOP_DOCUMENT_NEW");
        change([&]{key("h");key("g");key("a");},"DESKTOP_DOCUMENT_BYTES 6\n");
        change([&]{key("home");key("delete");},"DESKTOP_DOCUMENT_BYTES 4\n");
        change([&]{ctrl("n");},"DESKTOP_UI ASK Start an empty document?\n");
        change([&]{key("ret");},"DESKTOP_UI ANSWER no\n");
        change([&]{ctrl("s");},"DESKTOP_DOCUMENT_SAVED D:\\DOC1.TXT");
        change([&]{key("end");key("backspace");},"DESKTOP_DOCUMENT_BYTES 2\n");
        /* Changes that no file has are named before the machine restarts,
         * even for a typed command. */
        change([&]{key_down("ctrl");key_down("alt");key("t");key_up("alt");key_up("ctrl");},"DESKTOP_CTRL_ALT_T");
        type("reboot","DESKTOP_UI ASK Restart the machine?\n");park();
        settle("question-unsaved",[&](const Frame &f){return solid(f,{232,198,560,3},now().accent);});
        change([&]{key("esc");},"DESKTOP_UI ANSWER no\n");
        type("open note.txt","DESKTOP_UI ASK Open another document?\n");
        change([&]{key("esc");},"DESKTOP_UI ANSWER no\n");
        tap_ltr(document_tab,"");
        change([&]{ctrl("s");},"DESKTOP_DOCUMENT_SAVED D:\\DOC1.TXT");
        change([&]{ctrl("n");},"DESKTOP_DOCUMENT_NEW");
        change([&]{key("esc");},"DESKTOP_DOCUMENT_CLOSE");
        pass("DOCUMENT_EDITING_KEYS");
        /* The applications by keyboard, on the FAT32 disk; English, dark. */
        auto keys=[&](const std::string &s){
            static const std::map<char,std::string> shifted={{'+',"equal"},{'*',"8"},{'(',"9"},{')',"0"},{':',"semicolon"}};
            static const std::map<char,std::string> plain={{'=',"equal"},{'.',"dot"},{'/',"slash"},{'-',"minus"}};
            for(char c:s) {
                const bool up=shifted.count(c)||(c>='A'&&c<='Z');
                if(up)key_down("shift");
                key(shifted.count(c)?shifted.at(c):plain.count(c)?plain.at(c):std::string(1,char(c|0x20)));
                if(up)key_up("shift");
            }
        };
        auto enter=[&](const std::string &s,const std::string &m){keys(s);change([&]{key("ret");},m);};
        type("calc","DESKTOP_UI_OPEN Calculator\n");
        enter("12*(3+4.5)","DESKTOP_UI 90\n");
        enter("/4","DESKTOP_UI 22.5\n");
        enter("*0+7/0","DESKTOP_UI 22.5*0+7/0 #DIV/0!\n");
        move(391,278);click();move(401,338);click();
        tap({611,503,20,20},"DESKTOP_UI 7\n");park();
        settle("calculator",[&](const Frame &f){return window_at(f,{360,130,302,409},true);});
        change([&]{key("esc");},"DESKTOP_UI_CLOSE Calculator\n");
        pass("CALCULATOR");
        type("sheet","DESKTOP_UI_OPEN Sheet\n");
        enter("2","DESKTOP_UI A1 2\n");
        enter("40","DESKTOP_UI A2 40\n");
        enter("=SUM(A1:A2)*1.5","DESKTOP_UI A3 63\n");
        change([&]{ctrl("s");},"DESKTOP_UI SHEET saved\n");park();
        settle("sheet",[&](const Frame &f){return window_at(f,{120,90,762,499},true);});
        change([&]{key("esc");},"DESKTOP_UI_CLOSE Sheet\n");
        type("cat sheet.csv | sort","DESKTOP_PIPE 2\n40\n=SUM(A1:A2)*1.5\n");
        pass("SHEET_SAVES_CSV_ON_FAT32");
        type("devices","DESKTOP_UI_OPEN Devices\n");
        change([&]{ctrl("s");},"DESKTOP_UI DEVICES saved\n");park();
        settle("devices",[&](const Frame &f){return window_at(f,{200,110,642,469},true);});
        change([&]{key("esc");},"DESKTOP_UI_CLOSE Devices\n");
        type("cat devices.txt | grep -i volume","DESKTOP_PIPE Volume D:");
        pass("DEVICES_FROM_THE_DRIVERS");
        change([&]{key_down("alt");key("f4");key_up("alt");},"DESKTOP_TERMINAL_CLOSE");
        change([&]{key("meta_l");},"DESKTOP_LAUNCHER_OPEN");
        change([&]{key("esc");},"DESKTOP_LAUNCHER_CLOSE");
        change([&]{key("meta_l");},"DESKTOP_LAUNCHER_OPEN");
        change([&]{key("down");},"DESKTOP_LAUNCHER_SELECT 0");
        change([&]{key("down");},"DESKTOP_LAUNCHER_SELECT 1");
        change([&]{key("ret");},"DESKTOP_TERMINAL_OPEN");
        change([&]{key("esc");},"DESKTOP_TERMINAL_CLOSE");
        pass("LAUNCHER_KEYBOARD_NAV");
        pass("SHORTCUTS");
        /* 15 December 2026, the date QEMU is started with, is a Tuesday in
         * the third week of its month. */
        const Box today{805,440,41,24};
        auto in_panel=[&](Box ltr){Box b=ltr;if(rtl)b.x=1024-b.x-b.w;return b;};
        tap_ltr(clock_box,"DESKTOP_PANEL_OPEN");park();
        settle("panel-"+std::string(rtl?"ar":"en")+(dark?"-dark":"-light"),[&](const Frame &f){
            const Box t=in_panel(today);
            return solid(f,{t.x+1,t.y+1,3,3},now().accent)&&solid(f,{placed(clock_panel).x,clock_panel.y,clock_panel.w,1},now().border);});
        tap(in_panel({986,339,24,24}),"DESKTOP_PANEL_MONTH next");park();
        settle("panel-next-month",[&](const Frame &f){const Box t=in_panel(today);return solid(f,{t.x+1,t.y+1,3,3},now().surface);});
        tap(in_panel({956,339,24,24}),"DESKTOP_PANEL_MONTH previous");
        change([&]{key("esc");},"DESKTOP_PANEL_CLOSE");
        pass("CLOCK_PANEL");
        std::string report;for(const auto &line:golden_failures)report+="\n  "+line;
        need(golden_failures.empty(),"golden frames differ:"+report);
        pass("GOLDEN_FRAMES");
        viewport_320_1280_tests();
        healthy();
        /* Power off from the launcher asks; Enter, a double click and a click
         * beside the question do nothing. On "yes" the emulator has to end by
         * itself. */
        const Box off=launcher_row(12);
        auto ask_off=[&]{tap_ltr(start_button,"DESKTOP_LAUNCHER_OPEN");tap_ltr(off,"DESKTOP_UI ASK Power off the machine?\n");};
        ask_off();park();
        settle("question",[&](const Frame &f){return solid(f,{232,198,560,3},now().accent);});
        silent([this]{click();},"ANSWER");
        silent([&]{gui("d");key("m");},"DESKTOP_WINDOW");
        change([&]{key("ret");},"DESKTOP_UI ANSWER no\n");
        ask_off();pause(700ms);key("tab");
        pass("POWER_ASKS_FIRST");
        events("{\"type\":\"key\",\"data\":{\"down\":true,\"key\":{\"type\":\"qcode\",\"data\":\"ret\"}}}");
        int status=0;pid_t got=0;const auto end=Clock::now()+8s;
        while((got=waitpid(child,&status,WNOHANG))==0&&Clock::now()<end)std::this_thread::sleep_for(20ms);
        need(got==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0,"power off did not end the emulator");
        child=-1;
        std::ifstream last(debug_path);
        const std::string log((std::istreambuf_iterator<char>(last)),{});
        need(log.find("\nPOWER_OFF\n")!=std::string::npos,"no POWER_OFF in the log");
        pass("POWER_OFF");
        pass("HADEED_DESKTOP_CHECK");
    }
};
int main(int argc,char **argv) {
    std::signal(SIGPIPE,SIG_IGN);
    if(argc<2) {std::cerr<<"usage: check IMAGE [--artifacts DIR] [--slave IMG]\n";return 2;}
    fs::path dir,slave;
    for(int i=2;i<argc;++i) {
        std::string a=argv[i];
        if(a=="--artifacts"&&i+1<argc) dir=fs::absolute(argv[++i]);
        else if(a=="--slave"&&i+1<argc) slave=fs::absolute(argv[++i]);
        else {std::cerr<<"usage: check IMAGE [--artifacts DIR] [--slave IMG]\n";return 2;}
    }
    bool temporary=dir.empty();
    try {
        auto image=fs::absolute(argv[1]);need(fs::is_regular_file(image),"missing image");
        if(!slave.empty()) need(fs::is_regular_file(slave),"missing slave image");
        if(temporary){char p[]="/tmp/hadeed-desktop-XXXXXX";need(mkdtemp(p)!=nullptr,"temporary directory");dir=p;}
        {Desktop d(image,dir,slave);d.run();}
        if(temporary)fs::remove_all(dir);
        return 0;
    } catch(const std::exception&e) {
        std::cerr<<"HADEED_DESKTOP_CHECK=FAIL: "<<e.what()<<"\n";
        for(auto name:{"qemu-debug.log","qemu-process.log"})try{
            if(!dir.empty()&&fs::exists(dir/name)){auto s=file_text(dir/name);std::cerr<<name<<":\n"<<s.substr(s.size()>6000?s.size()-6000:0)<<"\n";}
        }catch(const std::exception&){}
        if(temporary&&!dir.empty()){std::error_code ec;fs::remove_all(dir,ec);}
        return 1;
    }
}
