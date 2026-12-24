// Line protocol over private pipes. Only HTTP requests enter via the TLS
// listener. Physical gestures and virtual time are controlled out of band.
#include "../../firmware/web/owner.h"
#include "../../firmware/ui/font5x7.h"
#include "http_fixture.h"
#include <iostream>
#include <sstream>
#include <memory>
#if ROOMTONE_STANDALONE
#include "../update/loop.h"
#endif
namespace web {extern Port port;}
using namespace web;
using namespace runtime;
namespace {
Clock samples{};
struct Wire {
    std::string data;
    size_t at{};
    unsigned pin{};
    bool up{true};
    Str address{};
    bool begin() {at=0;return true;}
    int read() {return at<data.size()?data[at++]:-1;}
    bool verify(Str origin,Local& cfg) {
        static const unsigned char fixture[]{1};
        cfg={{[](Str,Str){return true;},[](){},nullptr},{},{},origin,
             fixture,fixture,1,1,[](){return samples;},true};
#if ROOMTONE_STANDALONE
        cfg.allowed=trial::target.c_str();
#endif
        return origin.substr(0,18)=="https://127.0.0.1:";
    }
    bool connected(Str expected) {return up && expected==address;}
    void display(unsigned value){pin=value;}
    const char* invoke(Action a,const Local* c){return roomtone_web(a,c);}
    bool clear(){return true;}
};
#if ROOMTONE_STANDALONE
Guard<trial::Panel> guard;
constexpr auto board=trial::board;
#else
Guard<ui::Adv> guard;
constexpr auto board=Board::Adv;
#endif
constexpr unsigned width=board==Board::Atom?128:240, height=board==Board::Atom?128:135;
Result prior{};
ui::Sample drawn{};
void tick(unsigned key=0) {
    Signals s{{board,1,audio::rate,1,1,37}};
    s.ready=true;
    if(board==Board::Atom) s.high=!key;
    else s.key=key;
    s.displayed=drawn;
    port.receive(samples,s);
    Dispatch out{};
    if(port.exclusive) guard.maintenance_frame(samples,port.notice(),out);
    else guard.tick(samples,s,&prior,out);
    port.publish(samples,guard,out);
    if (out.draw) {
        const auto text=ui::render(out.frame);
        assert(ui::raster(text.lines,width,height,[](auto,auto,auto){return true;}));
        drawn=out.frame.revision;
    }
    // Only the DSP result is simulated here, as in tests/web/test.cpp.
    prior.first=samples;
    prior.session=out.ticket.session;
    prior.calibrated=true;
    assert(out.output==audio::Block{});
    samples+=block;
}
void advance() {for(int i=0;i<65;++i) tick();}
std::string read(std::istringstream& in) {
    std::string value;
    std::getline(in,value,'\t');
    return value;
}
}
int main(int argc,char** argv) {
    assert(argc==2);
#if ROOMTONE_STANDALONE
    esp_app_get_description()->version=trial::current.c_str();
    trial::failed_cleanup();
#else
    esp_app_get_description()->version="LNC-fixture";
#endif
    Wire wire{std::string("fixture\nsimulated\n")+argv[1]+"\n"};
    Owner<Wire> owner(wire,port);
    std::map<std::string,std::unique_ptr<httpd_req_t>> sockets;
    std::string line;
    while(std::getline(std::cin,line)) {
        std::istringstream in(line);
        const auto op=read(in);
        std::string result="ok";
        if(op=="start") {
            wire.up=true;
            wire.address=argv[1];
            owner.step(samples,true,false);
            assert(port.enabled && wire.pin);
            advance();
            // The candidate disappears before the first paired read.
            prior.estimate.reason="stabilizing";
            tick();
            prior.estimate.reason="silence";
        } else if(op=="pair") {
            if(!wire.pin) {
                owner.step(samples,false,true);
                owner.step(samples,true,false);
            }
            ui::Frame frame{};
            frame.lit=true;
            auto text=ui::render(frame);
            show_pin(frame,text,wire.pin);
            auto label=std::strstr(text.lines,"Pair ");
            assert(label && std::strlen(label+5)==8);
            unsigned rows=0;
            assert(ui::raster(text.lines,width,height,[&](auto,auto,auto){++rows;return true;}));
            assert(rows==height);
            result=label+5;
#if ROOMTONE_STANDALONE
        } else if(op=="maintain") {
            advance();
            assert(port.pending() && !port.exclusive && !trial::parked);
            for(unsigned i=0;i<110 && !port.exclusive;++i) tick(195);
            assert(port.exclusive && !guard.calibrated() && guard.mode()==Mode::Muted);
            trial::retire();
        } else if(op=="boot") {
            trial::reboot(board==Board::Adv);
#endif
        } else if(op=="listen") {
            advance();
            assert(guard.mode()==Mode::Listening);
        } else if(op=="prompt") {
            advance();
            assert(port.pending() && guard.mode()==Mode::Listening && !guard.snapshot().grants);
        } else if(op=="confirm" || op=="mismatch") {
            if (board==Board::Atom) for(unsigned i=0;i<100;++i) tick(1);
            if (op=="mismatch") {
                // Only the confirmation tick sees a peak incompatible with calibration.
                prior.estimate.valid=true;
                prior.estimate.hz=100;
            }
            tick(195);
            prior.estimate={};
            tick(board==Board::Atom?0:67);
            assert(!port.pending());
            if (op=="mismatch") assert(guard.mode()==Mode::Listening && !guard.snapshot().grants);
            else assert(guard.mode()==Mode::Waiting && guard.snapshot().grants==1);
        } else if(op=="stop") {
            tick();
            assert(guard.mode()==Mode::Locked && !port.pending());
        } else if(op=="expire") {
            for(unsigned i=0;i<300*second/block;++i) tick();
        } else if(op=="revoke") {
            owner.step(samples,false,true);
            assert(!port.pending());
        } else if(op=="disconnect" || op=="renumber") {
            if(op=="renumber") wire.address="https://127.0.0.2";
            else wire.up=false;
            owner.step(samples,false,false);
            assert(owner.off());
            assert(!port.enabled && !port.pending());
            sockets.clear();
        } else if(op=="lost") sockets.erase(read(in));
        else if(op=="http") {
            auto& socket=sockets[read(in)];
            if(!socket) socket=std::make_unique<httpd_req_t>();
            auto& r=*socket;
            const auto method=read(in),path=read(in);
            r.uri=path.c_str();
            r.method=method=="GET"?HTTP_GET:HTTP_POST;
            r.headers["Origin"]=read(in);
            r.headers["X-Sequence"]=read(in);
            r.headers["X-Session"]=read(in);
            r.body=read(in);
            if(path=="/firmware") {
                std::string bytes;
                for(size_t i=0;i<r.body.size();i+=2)
                    bytes+=char(std::stoi(r.body.substr(i,2),nullptr,16));
                r.body=bytes;
            }
            r.content_len=r.body.size();
            r.status.clear();
            r.response.clear();
            if(path=="/state") advance();
            const auto status=routes.at(path).handler(&r);
            assert(status==(path=="/firmware"?ESP_FAIL:ESP_OK));
            if(path=="/firmware" && r.status.empty()) r.status="200 OK";
            result=r.status.substr(0,3)+"\t"+r.response;
        } else return 2;
        std::cout<<result<<std::endl;
    }
}
