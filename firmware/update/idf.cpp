#include "update.h"
#include "../web/service.h"
#include "esp_app_desc.h"
#include "esp_flash.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_http_server.h"
#include <cstddef>

#if !ROOMTONE_STANDALONE || !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE || CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK
#error "Requires standalone rollback without eFuse changes"
#endif
static_assert(sizeof(esp_app_desc_t)==256 && offsetof(esp_app_desc_t, version)==16 &&
              offsetof(esp_app_desc_t, project_name)==48);
namespace web { extern Port port; }
extern "C" bool roomtone_release_audio();

namespace update {
namespace {
#if ROOMTONE_INTEGRATED && ROOMTONE_cardputer_adv
constexpr Str prefix="ADV-";
#elif ROOMTONE_INTEGRATED
constexpr Str prefix="A16-";
#elif ROOMTONE_cardputer_adv
constexpr Str prefix="adv-";
#else
constexpr Str prefix="a16-";
#endif

bool layout() {
    uint32_t size{};
    if (esp_flash_get_size(nullptr,&size)!=ESP_OK || size!=0x800000) return false;
    auto it=esp_partition_find(ESP_PARTITION_TYPE_ANY,ESP_PARTITION_SUBTYPE_ANY,nullptr);
    for (const auto& want:expected) {
        if (!it) return false;
        const auto* p=esp_partition_get(it);
        if (p->address!=want.offset || p->size!=want.size || p->type!=want.type ||
            p->subtype!=want.subtype || p->readonly || p->encrypted || std::strcmp(p->label,want.name)) {
            esp_partition_iterator_release(it);
            return false;
        }
        it=esp_partition_next(it);
    }
    if (!it) return true;
    esp_partition_iterator_release(it);
    return false;
}

struct Flash {
    const esp_partition_t* running=esp_ota_get_running_partition();
    const esp_partition_t* other=esp_ota_get_next_update_partition(nullptr);
    esp_ota_handle_t handle{};
    bool slots() const {
        return running && other && running!=other && running==esp_ota_get_boot_partition() &&
               running->address!=other->address && layout();
    }
    bool verified_running() const {
        if (!running) return false;
        esp_partition_pos_t pos{running->address,running->size};
        esp_image_metadata_t image{};
        return esp_image_verify(ESP_IMAGE_VERIFY,&pos,&image)==ESP_OK;
    }
    bool safe() const {
        esp_ota_img_states_t state{};
        return slots() && esp_ota_get_state_partition(running,&state)==ESP_OK && state==ESP_OTA_IMG_VALID && verified_running();
    }
    bool begin(unsigned size) { return esp_ota_begin(other,size,&handle)==ESP_OK; }
    bool write(const Byte* data,unsigned n) { return esp_ota_write(handle,data,n)==ESP_OK; }
    void abort() { esp_ota_abort(handle); }
    bool verify(unsigned size,const Policy& policy) {
        if (esp_ota_end(handle)!=ESP_OK) return false;
        esp_partition_pos_t pos{other->address,other->size};
        esp_image_metadata_t data{};
        esp_app_desc_t desc{};
        return esp_image_verify(ESP_IMAGE_VERIFY,&pos,&data)==ESP_OK && data.image_len==size &&
               esp_ota_get_partition_description(other,&desc)==ESP_OK &&
               !std::memcmp(desc.project_name,"roomtone",9) && !desc.version[31] &&
               Str(desc.version)==policy.target && desc.secure_version>policy.revision;
    }
    web::Clock (*clock)(){};
    web::Clock started{};
    bool authorized() const {
        return clock && web::port.enabled && web::port.exclusive && clock()-started<120*web::second;
    }
    bool select() { return safe() && authorized() && esp_ota_set_boot_partition(other)==ESP_OK; }
    bool recoverable() const { return slots() && esp_ota_check_rollback_is_possible(); }
    bool confirm() { return esp_ota_mark_app_valid_cancel_rollback()==ESP_OK; }
    bool rollback() { return esp_ota_mark_app_invalid_rollback_and_reboot()==ESP_OK; }
};

Policy policy(const char* target) {
    const auto* app=esp_app_get_description();
    bool trusted=false;
#if CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT
    trusted=!std::strcmp(app->project_name,"roomtone");
#endif
    return {prefix,app->version,target?target:"",app->secure_version,trusted};
}

struct Stream {
    httpd_req_t* request;
    const Flash& flash;
    bool live() const { return flash.authorized(); }
    int read(Byte* p,unsigned n) {
        if (!live()) return -1;
        return httpd_req_recv(request,reinterpret_cast<char*>(p),n);
    }
};
} // namespace

extern "C" bool roomtone_can_update(const char* version) {
    return policy(version).permits() && Flash{}.safe();
}
extern "C" const char* roomtone_update(httpd_req_t* r,const char* target,web::Clock (*now)()) {
    static std::atomic_flag used=ATOMIC_FLAG_INIT;
    if (!web::port.exclusive || !web::port.enabled || used.test_and_set()) return "busy";
    if (!roomtone_release_audio()) return "audio";
    Flash flash;
    flash.clock=now;
    flash.started=now();
    Stream stream{r,flash};
    return install(flash,stream,policy(target),r->content_len);
}
extern "C" bool roomtone_first_boot(bool test) {
    Flash flash;
    esp_ota_img_states_t state{};
    if (!flash.running || esp_ota_get_state_partition(flash.running,&state)!=ESP_OK) return false;
    if (state==ESP_OTA_IMG_VALID) return test;
    if (state!=ESP_OTA_IMG_PENDING_VERIFY) return false;
    const auto current=policy(nullptr);
    return first_boot(flash,true,test && current.trusted && identity(current.current,prefix) &&
                      flash.verified_running())==Boot::Confirmed;
}
} // namespace update
