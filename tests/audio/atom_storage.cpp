// Only the dedicated NVS calls exist in these headers. The production
// adapter must handle missing/invalid records and never open default NVS.
#include "../../tools/bench/atom_mic/main/storage.h"
#include <cassert>
#include <cstring>

namespace {
using history::Words;
using history::Fetch;
bool present{}, created{}, truncated{}, missing_blob{};
unsigned starts{}, opens{}, writes{};
nvs_type_t kind = NVS_TYPE_BLOB;
Words record{};
void partition(const char* name) { assert(!std::strcmp(name,"rt_hum")); }
}

const void* esp_partition_find_first(int type, int subtype, const char* name) {
    partition(name);
    assert(type == ESP_PARTITION_TYPE_DATA && subtype == ESP_PARTITION_SUBTYPE_DATA_NVS);
    return present ? &record : nullptr;
}

int nvs_flash_init_partition(const char* name) {
    partition(name);
    ++starts;
    return ESP_OK;
}

int nvs_open_from_partition(const char* name, const char* space, int mode, nvs_handle_t* handle) {
    partition(name);
    assert(!std::strcmp(space,"meter_v3") && starts);
    ++opens;
    if (mode == NVS_READONLY && !created) return ESP_ERR_NVS_NOT_FOUND;
    if (mode == NVS_READWRITE) created = true;
    *handle = mode == NVS_READWRITE ? 2 : 1;
    return ESP_OK;
}

int nvs_find_key(nvs_handle_t handle, const char* key, nvs_type_t* type) {
    assert(handle && created);
    if (std::strcmp(key,"r1")) return ESP_ERR_NVS_NOT_FOUND;
    *type = kind;
    return ESP_OK;
}
int nvs_get_blob(nvs_handle_t handle, const char* key, void* dst, std::size_t* size) {
    assert(handle && !std::strcmp(key,"r1") && *size == 24);
    if (missing_blob) return ESP_ERR_NVS_NOT_FOUND;
    if (truncated) --*size;
    std::memcpy(dst,record.data(),*size);
    return ESP_OK;
}
int nvs_set_blob(nvs_handle_t handle, const char* key, const void* src, std::size_t size) {
    assert(handle == 2 && !std::strcmp(key,"r1") && size == 24);
    std::memcpy(record.data(),src,size);
    ++writes;
    return ESP_OK;
}
int nvs_commit(nvs_handle_t handle) { assert(handle == 2); return ESP_OK; }
void nvs_close(nvs_handle_t handle) { assert(handle == 1); }

int main() {
    storage::Nvs nvs;
    Words words{};
    assert(!nvs.declared() && !nvs.open() && !nvs.write(1,words));
    assert(!starts && !opens && !writes);
    present = true;
    assert(nvs.declared() && !starts);
    assert(nvs.open() && starts == 1 && !created);
    assert(nvs.read(8,words) == Fetch::error && !nvs.write(8,words));
    history::Journal journal;
    assert(journal.load(nvs) && !journal.size() && !created && !writes);
    assert(journal.save(nvs,{{9300,9300,9300},-2}) && writes == 1);
    storage::Nvs again;
    history::Journal reboot;
    assert(again.open() && reboot.load(again) && reboot.at(0)->value.delta10 == -2);
    truncated = true;
    assert(!reboot.load(again));
    truncated = false;
    missing_blob = true;
    assert(!reboot.load(again));
    missing_blob = false;
    kind = NVS_TYPE_STR;
    assert(!reboot.load(again) && writes == 1);
}
