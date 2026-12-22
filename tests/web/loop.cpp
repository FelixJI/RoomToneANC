// Line protocol over private pipes. Only HTTP requests enter via the TLS
// listener. Physical gestures and virtual time are controlled out of band.
#include "../../firmware/web/service.h"
#include "../../firmware/ui/font5x7.h"
#include "http_fixture.h"
#include <iostream>
#include <sstream>
#include <memory>
namespace web {extern Port port;}
using namespace web;
using namespace runtime;
namespace {
Clock samples{};
Guard<ui::Adv> guard;
Result prior{};
ui::Sample drawn{};
void tick(unsigned key=0) {
    Signals s{{Board::Adv,1,audio::rate,1,1,37}};
    s.ready=true;
    s.key=key;
    s.displayed=drawn;
    port.receive(samples,s);
    Dispatch out{};
    guard.tick(samples,s,&prior,out);
    port.publish(samples,guard,out);
    if (out.draw) {
        const auto text=ui::render(out.frame);
        assert(ui::raster(text.lines,240,135,[](auto,auto,auto){return true;}));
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
    static const unsigned char fixture[]{1};
    Local config{{[](Str,Str){return true;},[](){},nullptr},"fixture","simulated",argv[1],
                 fixture,fixture,1,1,[](){return samples;},true};
    std::map<std::string,std::unique_ptr<httpd_req_t>> sockets;
    std::string line;
    while(std::getline(std::cin,line)) {
        std::istringstream in(line);
        const auto op=read(in);
        std::string result="ok";
        if(op=="start") {
            assert(roomtone_web(Action::Start,&config));
            advance();
        } else if(op=="pair") {
            const auto pin=roomtone_web(Action::Pair,nullptr);
            assert(pin && std::strlen(pin)==8);
            unsigned rows=0;
            assert(ui::raster(pin,240,135,[&](auto,auto,auto){++rows;return true;}));
            assert(rows==135);
            result=pin;
        } else if(op=="listen") {
            advance();
            assert(guard.mode()==Mode::Listening);
        } else if(op=="prompt") {
            advance();
            assert(port.pending() && guard.mode()==Mode::Listening && !guard.snapshot().grants);
        } else if(op=="confirm") {
            tick(195); tick(67);
            assert(!port.pending() && guard.mode()==Mode::Waiting && guard.snapshot().grants==1);
        } else if(op=="stop") {
            tick();
            assert(guard.mode()==Mode::Locked && !port.pending());
        } else if(op=="expire") {
            for(unsigned i=0;i<300*second/block;++i) tick();
        } else if(op=="revoke") {
            roomtone_web(Action::Revoke,nullptr);
            assert(!port.pending());
        } else if(op=="disconnect") {
            assert(Str(roomtone_web(Action::Disconnect,nullptr))=="off");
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
            r.content_len=r.body.size();
            r.status.clear();
            r.response.clear();
            if(path=="/state") advance();
            assert(routes.at(path).handler(&r)==ESP_OK);
            result=r.status.substr(0,3)+"\t"+r.response;
        } else return 2;
        std::cout<<result<<std::endl;
    }
}
