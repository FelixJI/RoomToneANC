#include "service.h"
#ifdef ESP_PLATFORM
#include "esp_https_server.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_random.h"
#include <new>

extern const char page[] asm("_binary_index_html_start");
extern const char script[] asm("_binary_app_js_start");
#else
#include "../../tests/web/http_fixture.h"
#endif

namespace web {
Port port;
#if ROOMTONE_STANDALONE
extern "C" bool roomtone_can_update(const char*);
extern "C" const char* roomtone_update(httpd_req_t*,const char*,Clock (*)());
static char allowed[32];
#endif
namespace {
httpd_handle_t server;
Service* service;
char local_code[9]{};
Clock (*clock_now)();
std::atomic_flag handling = ATOMIC_FLAG_INIT;
struct Release { ~Release() { handling.clear(); } };
Response reply; // single HTTPS server task
bool entropy(void* p, unsigned n) {
    // Station radio must be running before the local owner starts pairing.
    esp_fill_random(p,n);
    return true;
}
unsigned remaining() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT); }
template<size_t N> bool header(httpd_req_t* r, const char* key, char (&value)[N]) {
    size_t len = httpd_req_get_hdr_value_len(r,key);
    return !len || (len < N && httpd_req_get_hdr_value_str(r,key,value,N) == ESP_OK);
}

esp_err_t handler(httpd_req_t* r) {
    if (remaining() < 128*1024) port.shutdown();
    if (!port.enabled) {
        httpd_resp_set_status(r,"403 Forbidden");
        return httpd_resp_sendstr(r,"");
    }
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    httpd_resp_set_hdr(r,"X-Frame-Options","DENY");
    httpd_resp_set_hdr(r,"X-Content-Type-Options","nosniff");
    const Str path(r->uri);
    if (r->method == HTTP_GET && (path == "/" || path == "/app.js")) {
        httpd_resp_set_type(r,path=="/"?"text/html; charset=utf-8":"application/javascript");
        return httpd_resp_sendstr(r,path=="/"?page:script);
    }
    char body[33]{}, origin[96]{}, auth[49]{}, seq[11]{};
    if (!header(r,"Origin",origin) ||
        !header(r,"X-Session",auth) || !header(r,"X-Sequence",seq)) return ESP_FAIL;
#if ROOMTONE_STANDALONE
    if (path=="/firmware" && r->method==HTTP_POST) {
        if (handling.test_and_set()) return ESP_FAIL;
        Release release;
        auto* target=service->authorize_upload({"POST",path,origin,auth,seq,"",true},clock_now());
        if (!target) {
            httpd_resp_set_status(r,"403 Forbidden");
            httpd_resp_sendstr(r,"denied");
            return ESP_FAIL;
        }
        port.stage=Port::Stage::Uploading;
        const char* status=roomtone_update(r,target,clock_now);
        port.stage=std::strcmp(status,"restart") ? Port::Stage::Recovery : Port::Stage::Restart;
        port.shutdown();
        if (std::strcmp(status,"restart")) httpd_resp_set_status(r,"400 Bad Request");
        httpd_resp_sendstr(r,status);
        return ESP_FAIL; // never reuse a socket with an unread request tail
    }
#endif
    if (r->content_len >= sizeof body) return ESP_FAIL;
    size_t received = 0;
    while (received < r->content_len) {
        const int count = httpd_req_recv(r,body+received,r->content_len-received);
        if (count <= 0) return ESP_FAIL;
        received += count;
    }
    if (path == "/command" && !r->sess_ctx) {
        r->sess_ctx = new(std::nothrow) unsigned(0);
        if (!r->sess_ctx) return ESP_FAIL;
        r->free_ctx = [](void* ctx) {
            auto* id = static_cast<unsigned*>(ctx);
            port.lost(*id);
            delete id;
        };
    }
    {
        if (handling.test_and_set()) return ESP_FAIL;
        Release release;
        service->handle({r->method==HTTP_GET?"GET":"POST",path,origin,auth,seq,
                        Str(body,r->content_len),true},clock_now(),reply);
    }
    if (path == "/command" && reply.code==204)
        *static_cast<unsigned*>(r->sess_ctx) = port.pending();
    httpd_resp_set_status(r,reply.code==200?"200 OK":reply.code==204?"204 No Content":
        reply.code==409?"409 Conflict":reply.code==429?"429 Too Many Requests":
        reply.code==503?"503 Unavailable":"403 Forbidden");
    httpd_resp_set_type(r,path=="/state"?"application/json":"text/plain");
    const auto result = httpd_resp_sendstr(r,reply.body);
    std::memset(reply.body,0,sizeof reply.body);
    if (result != ESP_OK && r->sess_ctx) port.lost(*static_cast<unsigned*>(r->sess_ctx));
    return result;
}
} // namespace

// Local API. Credentials never pass through the HTTP router.

extern "C" const char* roomtone_web(Action action, const Local* config) {
    if (action == Action::Close || action == Action::Disconnect) port.shutdown();
    if (handling.test_and_set()) return nullptr;
    Release release;
    if (action == Action::Close || action == Action::Disconnect) {
        std::memset(local_code,0,sizeof local_code);
        if (server && httpd_ssl_stop(server) != ESP_OK) return nullptr;
        server = nullptr;
        if (service) service->close();
        service = nullptr;
        return "off";
    }
    if (action != Action::Start) {
        if (!service || !port.enabled) return nullptr;
        if (action == Action::Pair) {
            auto code = service->pair(clock_now());
            if (!code) return nullptr;
            std::memcpy(local_code,code,sizeof local_code);
            return local_code;
        }
        if (action == Action::Revoke) { service->revoke(); std::memset(local_code,0,sizeof local_code); }
        return service->address();
    }
    if (port.exclusive || server || service || !config || !config->verified || !config->now ||
        !config->cert || !config->cert_len || !config->key || !config->key_len) return nullptr;
    Network net=config->net;
    net.random=entropy;
    alignas(Service) static unsigned char storage[sizeof(Service)];
    Model model{
#if ROOMTONE_cardputer_adv
        "Cardputer ADV",
#else
        "AtomS3R V1B + A166",
#endif
        esp_app_get_description()->version, ui::Adv::capabilities.launcher_exit};
#if ROOMTONE_STANDALONE
    if (roomtone_can_update(config->allowed)) {
        std::memcpy(allowed,config->allowed,sizeof allowed);
        model.allowed=allowed;
    }
#endif
    service = new(storage) Service(port,model,net);
    clock_now=config->now;
    if (!service->configure(config->ssid,config->password) ||
        !service->online(config->origin,config->verified,remaining())) {
        service->close();
        service=nullptr;
        return nullptr;
    }
    httpd_ssl_config_t tls = HTTPD_SSL_CONFIG_DEFAULT();
    tls.httpd.max_open_sockets = 2;
    tls.httpd.stack_size = 12288;
    tls.httpd.task_priority = 2;
    tls.httpd.recv_wait_timeout = tls.httpd.send_wait_timeout = 2;
    tls.servercert=config->cert;
    tls.servercert_len=config->cert_len;
    tls.prvtkey_pem=config->key;
    tls.prvtkey_len=config->key_len;
    bool ok = httpd_ssl_start(&server,&tls)==ESP_OK;
    if (ok) {
        for (auto path : {"/","/app.js","/state","/pair","/command"
#if ROOMTONE_STANDALONE
                         ,"/firmware"
#endif
                         }) {
            httpd_uri_t route{};
            route.uri=path;
            route.method=Str(path)=="/" || Str(path)=="/app.js" || Str(path)=="/state" ? HTTP_GET : HTTP_POST;
            route.handler=handler;
            if (httpd_register_uri_handler(server,&route)!=ESP_OK) { ok=false; break; }
        }
    }
    if (ok && remaining() >= 128*1024) return service->address();
    port.shutdown();
    if (server && httpd_ssl_stop(server)!=ESP_OK) return nullptr;
    server=nullptr;
    service->close();
    service=nullptr;
    return nullptr;
}
} // namespace web
