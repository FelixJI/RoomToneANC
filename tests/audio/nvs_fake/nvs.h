#pragma once
#include <cstddef>

using nvs_handle_t = unsigned;
enum nvs_type_t { NVS_TYPE_BLOB, NVS_TYPE_STR };
enum { ESP_OK, ESP_ERR_NVS_NOT_FOUND, ESP_FAIL, NVS_READONLY, NVS_READWRITE };
int nvs_open_from_partition(const char*, const char*, int, nvs_handle_t*);
int nvs_find_key(nvs_handle_t, const char*, nvs_type_t*);
int nvs_get_blob(nvs_handle_t, const char*, void*, std::size_t*);
int nvs_set_blob(nvs_handle_t, const char*, const void*, std::size_t);
int nvs_commit(nvs_handle_t);
void nvs_close(nvs_handle_t);
