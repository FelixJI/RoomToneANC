#pragma once
#include "owner.h"
#include "driver/spi_master.h"
#include "driver/sdspi_host.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace diagnostics {
// Sole low-priority SPI3 owner. Never mount the Launcher's volume on its
// behalf. Requires a verified, latched card-change signal outside this class.
class Card {
    sdmmc_card_t* card_{};
    bool bus_{};
    int fd_{-1};
public:
    bool mount() {
        if (bus_ || card_) return false;
        spi_bus_config_t bus{};
        bus.mosi_io_num=14;
        bus.miso_io_num=39;
        bus.sclk_io_num=40;
        bus.quadwp_io_num=bus.quadhd_io_num=-1;
        if (spi_bus_initialize(SPI3_HOST,&bus,SPI_DMA_CH_AUTO)!=ESP_OK) return false;
        bus_=true;
        sdmmc_host_t host=SDSPI_HOST_DEFAULT();
        host.slot=SPI3_HOST;
        sdspi_device_config_t dev=SDSPI_DEVICE_CONFIG_DEFAULT();
        dev.host_id=SPI3_HOST;
        dev.gpio_cs=GPIO_NUM_12;
        esp_vfs_fat_mount_config_t config{};
        config.max_files=1; // no formatting, including on mount failure
        return esp_vfs_fat_sdspi_mount("/diag",&host,&dev,&config,&card_)==ESP_OK;
    }
    unsigned (*generation)() = nullptr;
    unsigned instance{};
    bool current(Mount m) const {
        return generation && m && m == instance && m == generation() && card_;
    }
    unsigned create(Mount m, unsigned slot) {
        if (!current(m) || fd_>=0) return 0;
        char path[24]{};
        std::snprintf(path,sizeof path,"/diag/RT%03u.CSV",slot);
        fd_=::open(path,O_WRONLY|O_CREAT|O_EXCL,0600);
        return fd_<0 ? 0u : unsigned(fd_)+1;
    }
    bool write(Mount m,unsigned handle,const char* line,unsigned n) {
        return fd_>=0 && handle==unsigned(fd_)+1 && current(m) &&
               ::write(fd_,line,n)==ssize_t(n) && current(m) && ::fsync(fd_)==0 && current(m);
    }
    void close(Mount, unsigned) { close(); }
    bool close() {
        if(fd_<0) return true;
        const int fd=fd_;
        fd_=-1;
        return ::close(fd)==0;
    }
    bool release() {
        const bool ok=close();
        if(card_ && esp_vfs_fat_sdcard_unmount("/diag",card_)!=ESP_OK) return false;
        card_=nullptr;
        if(bus_ && spi_bus_free(SPI3_HOST)!=ESP_OK) return false;
        bus_=false;
        return ok;
    }
};
}
