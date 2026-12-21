#include "../../firmware/web/service.h"
#include "http_fixture.h"
#include <cstdio>
namespace web {extern Port port;}
int main(){
    using namespace web;
    static const unsigned char test_material[]{1};
    Local local{{[](Str,Str){return true;},[](){},nullptr},"fixture","simulated","https://room.test",
                 test_material,test_material,1,1,[]()->Clock{return 100;},true};
    assert(!roomtone_web(Action::Address,nullptr));
    assert(roomtone_web(Action::Start,&local)==local.origin);
    assert(routes.size()==5 && !routes.count("/update"));
    httpd_req_t r;
    auto post=[&](const char* path, std::string body, const char* seq, const char* status){
        r.uri=path;
        r.method=HTTP_POST;
        r.headers["X-Sequence"]=seq;
        r.body=body;
        r.content_len=body.size();
        r.status.clear();
        assert(routes.at(path).handler(&r)==0 && r.status==status);
    };
    std::string pin(roomtone_web(Action::Pair,nullptr));
    post("/pair",pin,"","403 Forbidden");
    r.headers["Origin"]=local.origin;
    post("/pair",pin,"","200 OK");
    r.headers["X-Session"]=r.response;
    assert(r.response.size()==48);
    post("/command","stop","3","409 Conflict");
    post("/command","stop","2","204 No Content");
    post("/command","single","1","409 Conflict");
    post("/command","stop","2","409 Conflict");
    runtime::Signals s{};
    port.receive(100,s);
    assert(s.command==runtime::Command::Stop && !port.pending());
    post("/command","single","3","204 No Content");
    assert(port.pending());
    available=4096;
    post("/command","single","4","403 Forbidden");
    assert(!port.enabled && !port.pending());
    assert(Str(roomtone_web(Action::Close,nullptr))=="off");
    std::puts("HTTPS handler: fragmented body, origin, stop-before-arm, replay, low memory passed");
}
