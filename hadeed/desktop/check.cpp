#include "yyjson.h"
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
#include <memory>
#include <numeric>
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
static int sum(Pixel p) { return std::accumulate(p.begin(),p.end(),0); }
using Doc=std::unique_ptr<yyjson_doc,decltype(&yyjson_doc_free)>;
class Desktop {
    fs::path artifacts,image,debug_path,stderr_path;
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
        need(log.find("DESKTOP_FAIL")==log.npos&&log.find("EXC")==log.npos,"guest exception");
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
        auto end=Clock::now()+4s;
        while(Clock::now()<end) {auto f=shot(name);if(pred(f))return f;pause(60ms);}
        throw std::runtime_error("framebuffer assertion timed out: "+name);
    }
    void events(const std::string &s) {healthy();command("input-send-event","{\"events\":["+s+"]}");}
    void key(const std::string &q) {
        for(auto down:{"true","false"}) {events(std::string("{\"type\":\"key\",\"data\":{\"down\":")+down+",\"key\":{\"type\":\"qcode\",\"data\":"+quote(q)+"}}}");pause(80ms);}
    }
    void button(bool down) {events(std::string("{\"type\":\"btn\",\"data\":{\"down\":")+(down?"true":"false")+",\"button\":\"left\"}}");pause(80ms);}
    void click(){button(true);button(false);}
    void move(int x,int y) {
        need(x>=0&&x<1008&&y>=0&&y<746,"cursor bounds");
        while(px!=x||py!=y) {
            int dx=std::clamp(x-px,-48,48),dy=std::clamp(y-py,-48,48);std::string s;
            auto axis=[&](const char *a,int v){if(v){if(!s.empty())s+=",";s+="{\"type\":\"rel\",\"data\":{\"axis\":"+quote(a)+",\"value\":"+std::to_string(v)+"}}";}};
            axis("x",dx);axis("y",dy);events(s);px+=dx;py+=dy;pause(60ms);
        }
        wait_frame("pointer",[&](const Frame &f){return f.pixel(x,y+10)==Pixel{16,20,24}&&f.pixel(x+3,y+8)==Pixel{255,255,255};});
    }
    static bool visible(const Frame &f,int x=232,int y=168) {return f.pixel(x+18,y+62)==Pixel{236,242,249}&&f.pixel(x+14,y+12)==Pixel{180,44,29};}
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
    void fixed(const Frame &f,const std::string &name) {
        struct R {const char *name;int x,y,w,h;const char *expected;};
        static const R rects[]={
            {"moon",760,70,130,120,"5bd938f27298b9e6"},{"dunes",200,540,360,140,"b1bf791abe1cec31"},
            {"launcher-button",954,711,56,56,"fa2bc98a6a66d311"},{"memory-button",772,718,170,42,"e4618209d205f560"},
            {"title-bar",280,200,560,44,"6112064d57f209c7"},{"close-button",290,201,46,21,"c8161567002e4556"},
            {"dialog-button",714,482,102,34,"14d43ce2f0f44e3a"},{"launcher-menu",748,528,268,176,"e18f618d22585d17"},
            {"launcher-glass",748,528,268,176,"cb42e7af2cd5109e"},{"heading",880,24,112,56,"d47002392d699591"},
            {"hint",400,332,224,28,"60b98537a45d1094"},{"mixed-line",580,434,236,22,"b8879d4362fa69a5"}};
        for(const auto &r:rects) if(name==r.name) {
            auto actual=hash(f.region(r.x,r.y,r.w,r.h));
            need(actual==r.expected,"theme rectangle "+name+": "+actual+" expected "+r.expected);return;
        }
        throw std::runtime_error("unknown rectangle "+name);
    }
    void click_until(const std::string &m){size_t n=healthy().size();click();marker(m,n);}
    void theme() {
        move(60,480);auto desktop=wait_frame("09-theme-desktop",[](const Frame &f){return f.pixel(401,229)!=Pixel{247,251,255};});
        for(auto n:{"moon","dunes","launcher-button","memory-button","heading","hint"})fixed(desktop,n);
        pass("THEME_WALLPAPER_AND_TASKBAR");
        auto before=healthy().size();key("m");marker("DESKTOP_WINDOW_OPEN",before);
        auto window=wait_frame("10-theme-window",[](const Frame&f){return visible(f,280,200);});
        for(auto n:{"title-bar","close-button","dialog-button","mixed-line"})fixed(window,n);
        need(window.pixel(280,200)!=window.pixel(310,212),"window corner");
        std::array<int,5> below{};unsigned i=0;
        for(int y:{541,545,549,553,558}) below[i++]=sum(desktop.pixel(500,y))-sum(window.pixel(500,y));
        need(below[0]>below[1]&&below[1]>below[2]&&below[2]>below[3]&&below[3]>below[4]&&below[4]==0,"shadow fade");
        pass("THEME_WINDOW_FRAME_AND_SHADOW");
        need(window.pixel(900,721)[2]>desktop.pixel(900,721)[2]+30,"task active glow");pass("THEME_BUTTON_BEVEL");
        move(982,739);click_until("DESKTOP_LAUNCHER_OPEN");move(60,480);
        auto menu=wait_frame("13-theme-launcher",[&](const Frame&f){return f.pixel(800,560)!=desktop.pixel(800,560);});
        fixed(menu,"launcher-menu");before=healthy().size();key("esc");marker("DESKTOP_LAUNCHER_CLOSE",before);
        move(350,220);button(true);move(398,428);button(false);move(982,739);click_until("DESKTOP_LAUNCHER_OPEN");move(60,480);
        auto over=wait_frame("14-theme-glass",[&](const Frame&f){return sum(f.pixel(800,560))>sum(menu.pixel(800,560))+60;});
        need(over.pixel(800,560)!=Pixel{236,242,249},"launcher glass");fixed(over,"launcher-glass");pass("THEME_LAUNCHER_GLASS");
        move(880,666);click_until("DESKTOP_WINDOW_CLOSE");move(982,739);click_until("DESKTOP_LAUNCHER_OPEN");
        move(880,614);click_until("DESKTOP_WINDOW_OPEN");before=healthy().size();key("esc");marker("DESKTOP_WINDOW_CLOSE",before);
        move(60,480);wait_frame("15-theme-restored",[&](const Frame&f){return f.region(228,160,596,545)==desktop.region(228,160,596,545);});
        pass("THEME_LAUNCHER_ENTRIES");
    }
    void start() {
        fs::create_directories(artifacts);write_file(debug_path,{});
        auto cmd=split_command(std::getenv("QEMU")?std::getenv("QEMU"):"qemu-system-x86_64");
        std::string path;for(char c:image.string()){path+=c;if(c==',')path+=',';}
        const std::vector<std::string> args={"-machine","pc,accel=tcg","-m","64M","-vga","std","-nic","none","-rtc","base=2026-12-15T09:42:00,clock=vm","-snapshot",
            "-drive","file="+path+",format=raw,if=ide,index=0,media=disk","-boot","c","-display","none","-serial","none","-monitor","none","-no-reboot",
            "-qmp","stdio","-debugcon","file:"+debug_path.string(),"-global","isa-debugcon.iobase=0xe9","-device","isa-debug-exit,iobase=0xf4,iosize=0x04"};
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
        command("qmp_capabilities");marker("HADEED_DESKTOP_READY",0,15s);
    }
public:
    Desktop(fs::path img,fs::path dir):artifacts(std::move(dir)),image(std::move(img)),debug_path(artifacts/"qemu-debug.log"),stderr_path(artifacts/"qemu-process.log"){}
    ~Desktop(){
        if(wr>=0) close(wr);
        if(rd>=0) close(rd);
        if(child>0) {
            kill(child,SIGTERM);auto end=Clock::now()+2s;int status;pid_t result;
            do {result=waitpid(child,&status,WNOHANG);if(result!=0)break;std::this_thread::sleep_for(20ms);}while(Clock::now()<end);
            if(result==0){kill(child,SIGKILL);while(waitpid(child,&status,0)<0&&errno==EINTR){}}
        }
    }
    void terminal() {
        move(675,739);auto before=healthy().size();click();marker("DESKTOP_TERMINAL_OPEN",before);
        auto blank=wait_frame("14-terminal-open",[](const Frame&f){return sum(f.pixel(400,300))<120;});
        before=healthy().size();for(auto k:{"v","e","r","ret"})key(k);marker("DESKTOP_TERMINAL_RUN ver",before);
        const auto idle=hash(blank.region(318,240,560,40));
        auto typed=wait_frame("15-terminal-ver",[&](const Frame&f){return hash(f.region(318,240,560,40))!=idle;});
        need(hash(typed.region(318,240,560,40))!=idle,"terminal output drawn");
        before=healthy().size();key("esc");marker("DESKTOP_TERMINAL_CLOSE",before);
        pass("TERMINAL_COMMAND_RUNS");
    }
    void run() {
        start();auto base=wait_frame("01-desktop",[](const Frame&f){return f.pixel(20,200)==Pixel{18,48,93}&&f.pixel(500,730)==Pixel{40,43,61};});
        pass("FRAMEBUFFER_P6_1024X768_RGB");marker("DESKTOP_CLOCK 2026-12-15 Tue ");pass("RTC_DATE_AND_WEEKDAY");
        auto before=healthy().size();key("m");marker("DESKTOP_WINDOW_OPEN",before);
        wait_frame("02-keyboard-open",[](const Frame&f){return visible(f);});
        before=healthy().size();key("esc");marker("DESKTOP_WINDOW_CLOSE",before);
        auto restored=base.region(228,160,575,355);wait_frame("03-keyboard-close",[&](const Frame&f){return f.region(228,160,575,355)==restored;});
        pass("KEYBOARD_M_ESCAPE_AND_RESTORE");
        move(856,739);before=healthy().size();click();marker("DESKTOP_TASKBAR_CLICK",before);marker("DESKTOP_WINDOW_OPEN",before);
        wait_frame("04-mouse-open",[](const Frame&f){return visible(f);});pass("PS2_TASKBAR_CLICK");
        move(266,178);before=healthy().size();click();marker("DESKTOP_CLOSE_CLICK",before);marker("DESKTOP_WINDOW_CLOSE",before);
        auto corner=base.region(240,210,180,100);wait_frame("05-mouse-close",[&](const Frame&f){return f.region(240,210,180,100)==corner;});
        pass("PS2_WINDOW_CLOSE_AND_RESTORE");
        move(856,739);click_until("DESKTOP_WINDOW_OPEN");wait_frame("06-before-drag",[](const Frame&f){return visible(f);});
        move(350,190);auto clock=shot("drag-held").region(24,735,144,16);button(true);
        wait_frame("drag-held",[&](const Frame&f){return f.region(24,735,144,16)!=clock;});
        move(398,222);wait_frame("07-dragged",[&](const Frame&f){return visible(f,280,200)&&f.pixel(240,180)==base.pixel(240,180);});
        button(false);before=healthy().size();key("esc");marker("DESKTOP_WINDOW_CLOSE",before);
        auto center=base.region(500,220,150,80);wait_frame("08-final-desktop",[&](const Frame&f){return f.region(500,220,150,80)==center;});
        pass("PS2_WINDOW_DRAG_AND_RESTORE");theme();terminal();healthy();pass("HADEED_DESKTOP_CHECK");
    }
};
int main(int argc,char **argv) {
    std::signal(SIGPIPE,SIG_IGN);
    if(argc!=2&&(argc!=4||std::string(argv[2])!="--artifacts")) {std::cerr<<"usage: check IMAGE [--artifacts DIR]\n";return 2;}
    fs::path dir;bool temporary=argc==2;
    try {
        auto image=fs::absolute(argv[1]);need(fs::is_regular_file(image),"missing image");
        if(temporary){char p[]="/tmp/hadeed-desktop-XXXXXX";need(mkdtemp(p)!=nullptr,"temporary directory");dir=p;}
        else dir=fs::absolute(argv[3]);
        {Desktop d(image,dir);d.run();}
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
