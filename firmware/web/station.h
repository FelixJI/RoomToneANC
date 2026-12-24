#pragma once
#include "owner.h"
#include "driver/usb_serial_jtag.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace web {
extern Port port;
// Independent volatile credential provider. Absent in all offline builds.
// Must also attest exclusive USB, radio, event-loop and network ownership.
extern "C" bool roomtone_local_trust(const char*,Local*) __attribute__((weak));
extern "C" bool roomtone_clear_trust() __attribute__((weak));

class Station {
    inline static esp_netif_t* iface{};
    inline static bool loop{},wifi{},started{},usb{},borrowed{};
    inline static esp_event_handler_instance_t lost{},changed{},no_ip{};
    inline static std::atomic<bool> failed{},ready{},cancelled{};
    inline static char address[24]{};
    inline static esp_log_level_t prior_log{};
    inline static bool silenced{};
    static void event(void*,esp_event_base_t base,int32_t id,void* data) {
        if(base==IP_EVENT && id==IP_EVENT_STA_GOT_IP) {
            const auto* info=static_cast<ip_event_got_ip_t*>(data);
            char url[24]{};
            std::snprintf(url,sizeof url,"https://" IPSTR,IP2STR(&info->ip_info.ip));
            if(info->esp_netif==iface && !std::strcmp(url,address) && !failed) {
                ready=true;
                return;
            }
        }
        failed=true;
        port.shutdown();
    }
    static bool join(Str ssid,Str password) {
        if(cancelled || failed || wifi || iface || loop || esp_netif_init()!=ESP_OK ||
           esp_event_loop_create_default()!=ESP_OK) return false;
        loop=true;
        iface=esp_netif_create_default_wifi_sta();
        if(!iface) return false;
        prior_log=esp_log_level_get("wifi");
        silenced=true;
        esp_log_level_set("wifi",ESP_LOG_NONE);
        wifi_init_config_t init=WIFI_INIT_CONFIG_DEFAULT();
        init.nvs_enable=0;
        if(esp_wifi_init(&init)!=ESP_OK) return false;
        wifi=true;
        if(esp_wifi_set_storage(WIFI_STORAGE_RAM)!=ESP_OK ||
           esp_wifi_set_mode(WIFI_MODE_STA)!=ESP_OK ||
           esp_event_handler_instance_register(WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,event,nullptr,&lost)!=ESP_OK ||
           esp_event_handler_instance_register(IP_EVENT,IP_EVENT_STA_LOST_IP,event,nullptr,&no_ip)!=ESP_OK ||
           esp_event_handler_instance_register(IP_EVENT,IP_EVENT_STA_GOT_IP,event,nullptr,&changed)!=ESP_OK)
            return false;
        wifi_config_t cfg{};
        cfg.sta.threshold.authmode=WIFI_AUTH_WPA2_PSK;
        std::memcpy(cfg.sta.ssid,ssid.data(),ssid.size());
        std::memcpy(cfg.sta.password,password.data(),password.size());
        const auto err=esp_wifi_set_config(WIFI_IF_STA,&cfg);
        wipe(&cfg,sizeof cfg);
        if(err!=ESP_OK || esp_wifi_start()!=ESP_OK) return false;
        started=true;
        if(esp_wifi_connect()!=ESP_OK) return false;
        for(unsigned i=0;i<500 && !failed && !ready && !cancelled;++i) vTaskDelay(pdMS_TO_TICKS(20));
        return ready && !failed && !cancelled;
    }
    // Closing is serialized by Owner. Keep all handles until teardown succeeds.
    static void leave() { ready=false; }
    static bool detach(esp_event_base_t base,int id,esp_event_handler_instance_t& handler) {
        if(handler && esp_event_handler_instance_unregister(base,id,handler)!=ESP_OK) return false;
        handler=nullptr;
        return true;
    }
public:
    inline static std::atomic<unsigned> code{},sample{};
    static Clock clock() {
        // The LCD also checks the current block before drawing an invitation.
        return Clock(sample.load())*runtime::block;
    }
    static bool begin() {
        if(!roomtone_local_trust || !roomtone_clear_trust || usb_serial_jtag_is_driver_installed()) return false;
        usb_serial_jtag_driver_config_t config{};
        config.rx_buffer_size=256;
        config.tx_buffer_size=256;
        usb=usb_serial_jtag_driver_install(&config)==ESP_OK;
        return usb;
    }
    static int read() {
        unsigned char c{};
        int n=usb_serial_jtag_read_bytes(&c,1,0);
        return n==1?int(c):n==0?-1:-2;
    }
    static bool verify(const char* origin,Local& config) {
        if(std::strncmp(origin,"https://",8)!=0 || !roomtone_local_trust) return false;
        borrowed=true;
        if(!roomtone_local_trust(origin,&config) || !config.verified) return false;
        std::snprintf(address,sizeof address,"%s",origin);
        config.net={join,leave,nullptr};
        config.now=clock;
        return true;
    }
    static bool connected(const char* origin) {
        return !cancelled && !failed && ready && !std::strcmp(address,origin);
    }
    static void interrupt() {cancelled=true;port.shutdown();}
    static void reset() {cancelled=false;}
    static void display(unsigned digits) {code=digits;}
    static const char* invoke(Action a,const Local* config) {return roomtone_web(a,config);}
    static bool clear() {
        if(started) {
            esp_wifi_disconnect();
            if(esp_wifi_stop()!=ESP_OK) return false;
            started=false;
        }
        if(!detach(WIFI_EVENT,WIFI_EVENT_STA_DISCONNECTED,lost) ||
           !detach(IP_EVENT,IP_EVENT_STA_LOST_IP,no_ip) ||
           !detach(IP_EVENT,IP_EVENT_STA_GOT_IP,changed)) return false;
        if(wifi && esp_wifi_deinit()!=ESP_OK) return false;
        wifi=false;
        if(silenced) esp_log_level_set("wifi",prior_log);
        silenced=false;
        if(iface) esp_netif_destroy_default_wifi(iface);
        iface=nullptr;
        if(loop && esp_event_loop_delete_default()!=ESP_OK) return false;
        loop=false;
        if(usb && usb_serial_jtag_driver_uninstall()!=ESP_OK) return false;
        usb=false;
        if(borrowed && !roomtone_clear_trust()) return false;
        borrowed=false;
        wipe(address,sizeof address);
        failed=false;
        ready=false;
        return true;
    }
};
}
