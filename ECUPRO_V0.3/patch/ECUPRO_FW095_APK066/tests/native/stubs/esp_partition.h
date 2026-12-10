#pragma once
#include <cstddef>
#include <cstdint>
struct esp_partition_t{uint32_t address,size;};
#define ESP_OK 0
int esp_partition_read(const esp_partition_t*,size_t,void*,size_t);
