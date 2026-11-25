// SPDX-License-Identifier: MIT
// Host-only tests; lrzsz is executed as a separate process, never linked.
#include "../main/file_transfer_zmodem.cpp"
#include <cassert>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vector>
#include <string>
#include <fstream>

using namespace tab5_zmodem;
struct Wire {
    std::vector<uint8_t> in, out, file, source;
    size_t cursor = 0, source_pos = 0;
    uint64_t clock = 0, hinted = 0;
    uint32_t baud = 115200;
    bool simulate_baud = false;
    bool hint_known = false, fail_write = false, fail_finish = false, fail_begin = false;
    bool done = false, cancel = false, begin = false;
    bool fail_transport_after_save = false;
    size_t begins = 0, writes = 0, finishes = 0, seeks = 0;
    bool audit_ack_order = false;
    std::vector<std::string> events;
    std::vector<uint64_t> seek_offsets;
    std::string name;
    int fd = -1, txfd = -1;
    std::chrono::steady_clock::time_point origin = std::chrono::steady_clock::now();
    static uint64_t now(void* p) {
        auto& w = *static_cast<Wire*>(p);
        if (w.fd >= 0) return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now()-w.origin).count();
        return w.clock;
    }
    static int rd(void* p, uint32_t timeout) {
        auto& w = *static_cast<Wire*>(p);
        if (w.fd >= 0) {
            pollfd f{w.fd, POLLIN, 0};
            int r = poll(&f, 1, int(timeout));
            if (r < 0) return errno == EINTR ? -1 : -2;
            if (!r) return -1;
            unsigned char c;
            if (read(w.fd, &c, 1) != 1) return -2;
            w.in.push_back(c);
            return c;
        }
        if (w.cursor == w.in.size()) { w.clock += timeout; return -1; }
        if (w.simulate_baud) w.clock += (10000 + w.baud - 1) / w.baud;
        return w.in[w.cursor++];
    }
    static bool wr(void* p, const uint8_t* b, size_t n) {
        auto& w = *static_cast<Wire*>(p);
        if (w.fail_transport_after_save && w.done) return false;
        if (w.audit_ack_order && n >= 6 && std::memcmp(b,"**\030B03",6)==0) {
            assert(!w.fail_write && w.writes && !w.file.empty());
            w.events.push_back("ack");
        }
        if (w.audit_ack_order && n >= 6 && std::memcmp(b,"**\030B01",6)==0 && w.begin) {
            assert(w.done && !w.fail_finish);
            w.events.push_back("completion");
        }
        if (w.fd >= 0) {
            size_t done = 0;
            while (done < n) {
                ssize_t x = write(w.txfd >= 0 ? w.txfd : w.fd, b + done, n - done);
                if (x < 0 && errno == EINTR) continue;
                if (x <= 0) return false;
                done += size_t(x);
            }
        }
        if (w.simulate_baud) w.clock += (uint64_t(n) * 10000 + w.baud - 1) / w.baud;
        w.out.insert(w.out.end(), b, b+n); return true;
    }
    static int read_file(void* p, uint8_t* b, size_t n) {
        auto& w = *static_cast<Wire*>(p);
        n = std::min(n, w.source.size()-w.source_pos);
        std::copy_n(w.source.data()+w.source_pos, n, b); w.source_pos += n;
        return int(n);
    }
    static bool seek(void* p, uint64_t offset) {
        auto& w = *static_cast<Wire*>(p);
        ++w.seeks; w.seek_offsets.push_back(offset);
        if (offset > w.source.size()) return false;
        w.source_pos = size_t(offset); return true;
    }
    static bool start(void* p, const char* name, bool use_name, uint64_t size, bool known) {
        auto& w = *static_cast<Wire*>(p);
        assert(use_name); ++w.begins; w.name = name; w.hinted = size; w.hint_known = known;
        if (w.fail_begin) return false;
        w.begin = true; return true;
    }
    static bool write_file(void* p, const uint8_t* b, size_t n) {
        auto& w = *static_cast<Wire*>(p);
        assert(w.begin && !w.done); ++w.writes;
        if (w.fail_write) return false;
        w.file.insert(w.file.end(), b, b+n);w.events.push_back("write");return true;
    }
    static bool finish(void* p) {
        auto& w = *static_cast<Wire*>(p);
        assert(w.begin); ++w.finishes;
        if (w.fail_finish) return false;
        w.done = true;w.events.push_back("finish");return true;
    }
    static bool cancelled(void* p) { return static_cast<Wire*>(p)->cancel; }
    ft_io_t io() {
        ft_io_t i;
        i.context=this; i.now_ms=now; i.read_byte=rd; i.write_bytes=wr;
        i.read_file=read_file; i.seek_file=seek; i.begin_receive=start;
        i.write_file=write_file; i.finish_receive=finish; i.cancelled=cancelled;
        i.baud_rate=baud;
        return i;
    }
};

// A separate in-memory primitive context constructs incoming test frames.
struct Encoder {
    zmodem_t z;
    std::vector<uint8_t> wire;
    explicit Encoder(bool crc32=true) {
        z.cbdata=this; z.can_fcs_32=crc32; z.escape_ctrl_chars=true;
        z.send_byte=[](void* p, uint8_t b, unsigned) { static_cast<Encoder*>(p)->wire.push_back(b); return 0; };
        z.flush=[](void*) {};
    }
    void header(int type, uint32_t pos=0, bool hex=true) { assert(zmodem_send_pos_header(&z,type,pos,hex)==0); }
    void init(bool crc32=true, unsigned buf=1024) {
        uint8_t b[5]={ZRINIT,uint8_t(buf),uint8_t(buf>>8),0,uint8_t((crc32?32:0)|64)};
        assert(zmodem_send_hex_header(&z,b)==0);
    }
    void data(const std::vector<uint8_t>& b, int tail=ZCRCW) {
        assert(zmodem_send_data_subpkt(&z,uint8_t(tail),const_cast<uint8_t*>(b.data()),b.size())==0);
    }
    void file(const std::string& name="FILE.BIN", const std::string& meta="3") {
        uint8_t b[5]={ZFILE,0,0,0,1}; assert(zmodem_send_bin_header(&z,b)==0);
        std::vector<uint8_t> info(name.begin(),name.end()); info.push_back(0);
        info.insert(info.end(),meta.begin(),meta.end()); info.push_back(0); data(info);
    }
    void chunk(uint32_t p, const std::vector<uint8_t>& bytes, int tail=ZCRCW) {
        header(ZDATA,p,false); data(bytes,tail);
    }
    void end(uint32_t p, bool oo=true) {
        header(ZEOF,p); header(ZFIN);
        if (oo) { wire.push_back('O');wire.push_back('O'); }
    }
};
static ft_result_t receive(Wire& w, const Encoder& e) {
    w.in=e.wire; auto io=w.io(); ft_request_t r; r.direction=ft_direction_t::RECEIVE;
    return ft_run_zmodem(r,io,0);
}
static ft_result_t send(Wire& w, const Encoder& e) {
    w.in=e.wire; auto io=w.io(); ft_request_t r; std::strcpy(r.filename,"FILE.BIN");
    return ft_run_zmodem(r,io,w.source.size());
}
static size_t hex_count(const std::vector<uint8_t>& w, int type) {
    char text[7]; std::snprintf(text,sizeof(text),"**\030B%02x",type);
    auto at=w.begin(); size_t n=0;
    while ((at=std::search(at,w.end(),text,text+6))!=w.end()) { ++n; ++at; }
    return n;
}
static std::vector<uint8_t> binary(size_t n) {
    std::vector<uint8_t> b(n); for(size_t i=0;i<n;++i)b[i]=uint8_t(i); return b;
}
static void tests() {
    // Independent published CRC known-answer vectors, including empty input.
    uint16_t c16=0; uint32_t c32=0xffffffffu;
    for (uint8_t c : std::string("123456789")) {c16=ucrc16(c,c16);c32=ucrc32(c,c32);}
    assert(c16==0x31c3 && ~c32==0xcbf43926u);
    for(bool crc32 : {false,true}) {
        for(size_t n : {size_t(0),size_t(1),size_t(1023),size_t(1024),size_t(1025),size_t(8193)}) {
            Wire w; Encoder e(crc32); auto bytes=binary(n); e.header(ZRQINIT); e.file();
            for(size_t p=0;p<n;p+=1024) e.chunk(uint32_t(p),{bytes.begin()+p,bytes.begin()+std::min(n,p+1024)});
            e.end(uint32_t(n)); e.wire.insert(e.wire.end(), {'$',' '});
            auto r=receive(w,e);
            assert(r.success && r.clean_end && r.saved && r.bytes==n && w.file==bytes);
            assert(w.begins==1 && w.finishes==1 && w.cursor+2==w.in.size());
            assert(w.hinted==3 && w.hint_known); // length is estimate, not cutoff
        }
    }
    { // Hex ZFILE and following data use CRC16 even after binary32 elsewhere.
        Wire w; Encoder e(false); e.header(ZFILE); e.data({'F',0,'0',0}); e.end(0);
        auto r=receive(w,e); assert(r.success && r.saved);
    }
    { Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.end(3);w.fail_write=true;
      auto r=receive(w,e);assert(!r.saved && !r.clean_end && hex_count(w.out,ZACK)==0 && w.finishes==0); }
    { Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.end(3);w.fail_finish=true;
      auto r=receive(w,e);assert(!r.saved && !r.clean_end && hex_count(w.out,ZRINIT)==1); }
    { Wire w;Encoder e;e.file();e.end(0);w.fail_begin=true;
      auto r=receive(w,e);assert(!r.saved && hex_count(w.out,ZACK)==0 && w.writes==0); }
    { Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.end(3,false);
      auto r=receive(w,e);assert(!r.success && r.saved && !r.clean_end && std::strstr(r.message,"saved") && w.clock<=13000); }
    { Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.end(3);w.fail_transport_after_save=true;
      auto r=receive(w,e);assert(r.saved && !r.success && !r.clean_end); }
    { // Bad CRC is never written; subsequent same-session replay succeeds.
      Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.wire[e.wire.size()-2]^=1;
      e.chunk(0,{1,2,3});e.end(3);auto r=receive(w,e);
      assert(r.success && r.retries>=1 && w.writes==1 && w.file==std::vector<uint8_t>({1,2,3})); }
    { // Lost ACK -> duplicate ZDATA discarded -> ZRPOS(current), no duplicate write.
      Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.chunk(0,{1,2,3});e.end(3);
      auto r=receive(w,e);assert(r.success && w.writes==1 && r.retries>=1); }
    { Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.header(ZEOF,2);e.end(3);
      auto r=receive(w,e);assert(r.success && r.retries==1 && w.finishes==1); }
    { Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.header(ZEOF,3);e.file("SECOND.BIN");e.header(ZFIN);e.wire.insert(e.wire.end(),{'O','O'});
      auto r=receive(w,e);assert(!r.success && r.saved && r.clean_end && w.begins==1 && hex_count(w.out,ZSKIP)==1); }
    { Wire w;Encoder e;e.file();e.header(ZEOF,0);e.file("SECOND.BIN");
      auto r=receive(w,e);assert(!r.success && r.saved && !r.clean_end && w.clock<=13000); }
    for(const std::string& name : std::vector<std::string>{"", "../bad", "dir/file", "C:FILE", "..", ".", "a\\b", std::string(128,'A'), "A\nB"}) {
      Wire w;Encoder e;e.file(name);auto r=receive(w,e);assert(!r.success && w.begins==0); }
    for(const std::string meta : {"-1","2147483648","9999999999999999999999999","3x"}) {
      Wire w;Encoder e;e.file("F",meta);auto r=receive(w,e);assert(!r.saved && w.begins==0); }
    { Wire w;Encoder e;e.file("F","");e.chunk(0,{0,26});e.end(2);
      auto r=receive(w,e);assert(r.success && !w.hint_known && w.file==std::vector<uint8_t>({0,26})); }
    { Wire w;Encoder e;e.file();e.chunk(0,binary(1025));auto r=receive(w,e);assert(!r.saved && w.writes==0); }
    { Wire w;Encoder e;e.header(ZCOMMAND);auto r=receive(w,e);assert(!r.success && w.begins==0 && hex_count(w.out,ZACK)==0); }
    { Wire w;Encoder e;e.wire={24,24,24,24,24};auto r=receive(w,e);assert(!r.success && !r.clean_end && w.clock==0); }
    { Wire w;Encoder e;w.cancel=true;auto r=receive(w,e);assert(!r.success && !r.clean_end && w.clock==0); }
    { Wire w;Encoder e;e.file();for(int i=0;i<12;++i)e.chunk(1,{1});auto r=receive(w,e);assert(!r.saved && r.retries<=11 && w.writes==0); }
    { Wire w;Encoder e;e.wire.resize(70000,'x');auto r=receive(w,e);assert(!r.clean_end && !r.saved); }
    for(bool crc32 : {false,true}) {
      Wire w;w.source={0,24,26};Encoder e;e.init(crc32);e.header(ZRPOS);e.header(ZACK,3);e.init(crc32);e.header(ZFIN);
      auto r=send(w,e);assert(r.success && r.clean_end && !r.saved && r.bytes==3 && w.seeks==1);
      assert(w.out[0]=='*' && std::search(w.out.begin(),w.out.end(),"rz\r","rz\r"+3)==w.out.end());
    }
    { // ZRPOS during same session forces seek and retransmission.
      Wire w;w.source=binary(1025);Encoder e;e.init();e.header(ZRPOS);e.header(ZRPOS,0);
      e.header(ZACK,1024);e.header(ZACK,1025);e.init();e.header(ZFIN);
      auto r=send(w,e);assert(r.success && r.bytes==1025 && r.retries==1 && w.seek_offsets==std::vector<uint64_t>({0,0})); }
    { // ACK loss followed by already-committed ZRPOS(3).
      Wire w;w.source={1,2,3};Encoder e;e.init();e.header(ZRPOS);e.header(ZACK,0);e.header(ZRPOS,3);e.init();e.header(ZFIN);
      auto r=send(w,e);assert(r.success && w.seek_offsets==std::vector<uint64_t>({0,3})); }
    { Wire w;w.source={1,2,3};Encoder e;e.init();e.header(ZRPOS,1);auto r=send(w,e);assert(!r.success && w.seeks==0); }
    { Wire w;w.source={1,2,3};Encoder e;e.init();e.header(ZRPOS);e.header(ZRPOS,4);auto r=send(w,e);assert(!r.success); }
    { Wire w;w.source={1,2,3};Encoder e;e.init();e.header(ZRPOS);e.header(ZACK,3);e.init();
      auto r=send(w,e);assert(!r.success && !r.clean_end && r.bytes==3 && w.clock<=13000); }
    { Wire w;Encoder e;auto r=receive(w,e);assert(!r.success && w.clock<=33000); }
    { Wire w;auto io=w.io();ft_request_t r;auto result=ft_run_zmodem(r,io,FT_MAX_FILE_SIZE+1);assert(!result.success && w.out.empty()); }
    for (uint32_t baud : {300u,1200u,2400u,9600u}) {
      Wire w;w.baud=baud;w.simulate_baud=true;w.source.assign(1024,0);
      Encoder e;e.init();e.header(ZRPOS);e.header(ZACK,1024);e.init();e.header(ZFIN);
      auto r=send(w,e);assert(r.success && r.clean_end && r.bytes==1024);
      Wire rx;rx.baud=baud;rx.simulate_baud=true;Encoder incoming;
      incoming.file("F","1024");incoming.chunk(0,w.source);incoming.end(1024);
      auto received=receive(rx,incoming);assert(received.success && rx.file==w.source);
    }
    { Wire w;w.audit_ack_order=true;Encoder e;e.file();e.chunk(0,{1,2,3});e.end(3);
      auto r=receive(w,e);assert(r.success && w.events==std::vector<std::string>({"write","ack","finish","completion"})); }
    { // CRC32 truncated at every CRC byte; no negative shift/partial commit.
      for(size_t missing=1;missing<=4;++missing) {
        Wire w;Encoder e;e.file();e.chunk(0,{1,2,3});e.wire.resize(e.wire.size()-1-missing);
        auto r=receive(w,e);assert(!r.saved && w.writes==0 && hex_count(w.out,ZACK)==0);
      } }
    { Wire w;Encoder e(false);e.header(ZSINIT);e.data({'r','m',' ','x',0});e.file();e.end(0);
      auto r=receive(w,e);assert(r.success && hex_count(w.out,ZACK)==1);
      assert(std::search(w.out.begin(),w.out.end(),"rm x","rm x"+4)==w.out.end()); }
    for(uint8_t conversion : {uint8_t(2),uint8_t(3)}) {
      Wire w;Encoder e;uint8_t hdr[5]={ZFILE,0,0,0,conversion};assert(zmodem_send_bin_header(&e.z,hdr)==0);
      e.data({'F',0,'0',0});auto r=receive(w,e);assert(!r.saved && w.begins==0);
    }
    { Wire w;Encoder e;e.wire={'*',24,'a'};auto r=receive(w,e);assert(!r.saved && w.begins==0); }
    { Wire w;Encoder e;e.file();e.header(ZDATA,0,false);for(int i=0;i<12;++i)e.data({},ZCRCG);
      auto r=receive(w,e);assert(!r.saved && w.writes==0 && w.clock==0); }
    { Wire w;Encoder e;for(int i=0;i<12;++i)e.header(ZRQINIT);auto r=receive(w,e);assert(!r.saved && w.clock==0); }
    { Wire w;Encoder e;e.file();e.header(ZEOF,0);e.header(ZFIN);e.header(ZFIN);e.wire.insert(e.wire.end(),{'O','O','$'});
      auto r=receive(w,e);assert(r.success && w.cursor+1==w.in.size()); }
    std::cout<<"ZMODEM host state/fault/CRC tests: PASS\n";
}
static std::vector<uint8_t> load(const char* path) {
    std::ifstream f(path,std::ios::binary); assert(f.good());return {std::istreambuf_iterator<char>(f),{}};
}
static int lrzsz(int argc,char**argv) {
    assert(argc>=5);
    bool send_direction=std::string(argv[2])=="send";
    bool crc16=argc>5 && std::string(argv[5])=="crc16";
    bool peer_errors=argc>5 && std::string(argv[5])=="peer-errors";
    int master,slave;termios t{};
    assert(openpty(&master,&slave,nullptr,nullptr,nullptr)==0);
    assert(tcgetattr(slave,&t)==0);cfmakeraw(&t);assert(tcsetattr(slave,TCSANOW,&t)==0);
    int output_pipe[2];assert(pipe(output_pipe)==0);
    pid_t pid=fork();assert(pid>=0);
    if(pid==0) {
        close(master);close(output_pipe[0]);dup2(slave,0);dup2(output_pipe[1],1);
        close(output_pipe[1]);close(slave);
        int log=open("/tmp/tab5-zmodem-lrzsz.log",O_CREAT|O_TRUNC|O_WRONLY,0600);dup2(log,2);close(log);
        if(send_direction) {
            assert(chdir(argv[4])==0);
            if(peer_errors) execlp("rz","rz","-b","-e","-p","--errors","10000",static_cast<char*>(nullptr));
            execlp("rz","rz","-b","-e","-p",static_cast<char*>(nullptr));
        } else if(crc16) execlp("sz","sz","-b","-e","-o","-L","1024","-l","1024",argv[3],static_cast<char*>(nullptr));
        else execlp("sz","sz","-b","-e","-L","1024","-l","1024",argv[3],static_cast<char*>(nullptr));
        _exit(127);
    }
    // lsz flushes its tty at exit; a pipe for stdout preserves final OO while
    // stdin remains a genuine raw tty for its Unix termios implementation.
    close(output_pipe[1]);
    Wire w;w.fd=output_pipe[0];w.txfd=master;auto io=w.io();ft_request_t req;
    req.direction=send_direction?ft_direction_t::SEND:ft_direction_t::RECEIVE;
    if(send_direction) {w.source=load(argv[3]);std::strcpy(req.filename,"FILE.BIN");}
    auto result=ft_run_zmodem(req,io,w.source.size());
    if(!send_direction && result.saved) {
        std::ofstream f(argv[4],std::ios::binary);f.write(reinterpret_cast<const char*>(w.file.data()),w.file.size());assert(f.good());
    }
    int status=0;pid_t waited=0;
    for(int i=0;i<100 && !(waited=waitpid(pid,&status,WNOHANG));++i) usleep(10000);
    if(!waited) {kill(pid,SIGKILL);waitpid(pid,&status,0);}
    close(master);close(slave);close(output_pipe[0]);
    std::cerr<<"success="<<result.success<<" saved="<<result.saved<<" clean_end="<<result.clean_end
             <<" bytes="<<result.bytes<<" retries="<<result.retries<<" message="<<result.message
             <<" peer="<<status<<"\n";
    if (!result.success) {
        std::ofstream in("/tmp/tab5-zmodem-wire-in.bin",std::ios::binary);
        in.write(reinterpret_cast<const char*>(w.in.data()),w.in.size());
        std::ofstream out("/tmp/tab5-zmodem-wire-out.bin",std::ios::binary);
        out.write(reinterpret_cast<const char*>(w.out.data()),w.out.size());
    }
    return result.success && result.clean_end && WIFEXITED(status) && WEXITSTATUS(status)==0
        && (!peer_errors || result.retries>0) ? 0 : 1;
}
int main(int argc,char**argv) {
    if(argc>1 && std::string(argv[1])=="--lrzsz")return lrzsz(argc,argv);
    tests();return 0;
}
