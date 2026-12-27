#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace sniper {

void log_ring_begin();
void log_ring_add(const std::string& line);
uint32_t log_ring_start();
size_t log_ring_read(uint32_t& at, char* out, size_t want);

}
