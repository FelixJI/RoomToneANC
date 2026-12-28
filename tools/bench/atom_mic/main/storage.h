#pragma once
#include "history.h"
#include "esp_partition.h"
#include "nvs_flash.h"
#include "nvs.h"

namespace storage {
// The label must already exist in the device's data/NVS partition
// table. No registration, fallback to default NVS, erase or migration.
class Nvs {
    static constexpr char partition[] = "rt_hum";
    static constexpr char space[] = "meter_v3";
    static constexpr const char* keys[] = {"r0","r1","r2","r3","r4","r5","r6","r7"};
    static_assert(history::slots == sizeof(keys)/sizeof(keys[0]));
    nvs_handle_t handle{};
    bool ready{}, writing{};
public:
    bool declared() const {
        return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
            ESP_PARTITION_SUBTYPE_DATA_NVS, partition) != nullptr;
    }
    // Only after an intentional log request or a completed scan. NVS
    // initialization itself may manage pages on the dedicated partition.
    bool open() {
        if (ready) return true;
        if (!declared() || nvs_flash_init_partition(partition) != ESP_OK) return false;
        const auto result = nvs_open_from_partition(partition, space, NVS_READONLY, &handle);
        if (result == ESP_ERR_NVS_NOT_FOUND) {
            handle = 0;
            ready = true;
            return true;
        }
        ready = result == ESP_OK;
        return ready;
    }

    history::Fetch read(unsigned slot, history::Words& data) const {
        using history::Fetch;
        if (!ready || slot >= history::slots) return Fetch::error;
        if (!handle) return Fetch::empty;
        nvs_type_t type{};
        const auto found = nvs_find_key(handle, keys[slot], &type);
        if (found == ESP_ERR_NVS_NOT_FOUND) return Fetch::empty;
        if (found != ESP_OK || type != NVS_TYPE_BLOB) return Fetch::error;
        size_t size = data.size()*sizeof(data[0]);
        const auto status = nvs_get_blob(handle, keys[slot], data.data(), &size);
        return status == ESP_OK && size == data.size()*sizeof(data[0]) ? Fetch::found : Fetch::error;
    }

    bool write(unsigned slot, const history::Words& data) {
        if (!ready || slot >= history::slots) return false;
        if (!writing) {
            if (handle) nvs_close(handle);
            handle = 0;
            if (nvs_open_from_partition(partition, space, NVS_READWRITE, &handle) != ESP_OK)
                return false;
            writing = true;
        }
        return nvs_set_blob(handle, keys[slot], data.data(), data.size()*sizeof(data[0])) == ESP_OK;
    }
    bool commit() { return writing && nvs_commit(handle) == ESP_OK; }
};
}
