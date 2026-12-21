#pragma once
#include <cassert>
#include <string>
#include <map>
#include <cstring>

using esp_err_t=int;
using httpd_handle_t=void*;
constexpr int HTTP_GET=1, HTTP_POST=2, ESP_OK=0, ESP_FAIL=-1, MALLOC_CAP_INTERNAL=1, MALLOC_CAP_8BIT=2;
constexpr char page[]="page", script[]="script";
struct httpd_req_t {
    const char* uri{};
    int method{};
    size_t content_len{};
    void* sess_ctx{};
    void (*free_ctx)(void*){};
    std::string body,response,status;
    std::map<std::string,std::string> headers;
    ~httpd_req_t() { if (free_ctx) free_ctx(sess_ctx); }
};
struct httpd_uri_t {
    const char* uri;
    int method;
    int (*handler)(httpd_req_t*);
};
struct httpd_ssl_config_t {
    struct { unsigned max_open_sockets,stack_size,task_priority,recv_wait_timeout,send_wait_timeout; } httpd;
    const unsigned char *servercert,*prvtkey_pem;
    unsigned servercert_len,prvtkey_len;
};
inline httpd_ssl_config_t HTTPD_SSL_CONFIG_DEFAULT(){ return {}; }
inline unsigned available=200000;
inline unsigned heap_caps_get_free_size(int){return available;}
inline void esp_fill_random(void* p,unsigned n){static unsigned counter; std::memset(p,++counter,n);}
struct Description {const char* version="adv-fixture";};
inline Description* esp_app_get_description(){static Description d;return &d;}
inline int httpd_ssl_start(void** h,httpd_ssl_config_t* t){assert(t->httpd.max_open_sockets==2);*h=&available;return 0;}
inline int httpd_ssl_stop(bool){return 0;}
inline std::map<std::string,httpd_uri_t> routes;
inline int httpd_register_uri_handler(bool,const httpd_uri_t* r){routes[r->uri]=*r;return 0;}
inline void httpd_resp_set_hdr(httpd_req_t*,const char*,const char*){}
inline void httpd_resp_set_type(httpd_req_t*,const char*){}
inline void httpd_resp_set_status(httpd_req_t* r,const char* status){r->status=status;}
inline int httpd_resp_sendstr(httpd_req_t* r,const char* data){r->response=data;return 0;}
inline size_t httpd_req_get_hdr_value_len(httpd_req_t* r,const char* k){return r->headers[k].size();}
inline int httpd_req_get_hdr_value_str(httpd_req_t* r,const char* k,char* v,size_t n){
    if (r->headers[k].size()>=n) return -1;
    std::strcpy(v,r->headers[k].c_str());return 0;
}
inline int httpd_req_recv(httpd_req_t* r,char* buf,size_t n){
    n=std::min({n,r->body.size(),size_t(3)});
    r->body.copy(buf,n); r->body.erase(0,n);return int(n);
}
