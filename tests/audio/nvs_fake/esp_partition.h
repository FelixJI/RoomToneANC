#pragma once
enum { ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS };
const void* esp_partition_find_first(int type, int subtype, const char* name);
