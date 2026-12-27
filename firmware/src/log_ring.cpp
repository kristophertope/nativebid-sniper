#include "log_ring.h"

#include <esp_attr.h>

#include <mutex>

namespace sniper {

namespace {

constexpr uint32_t RING_SIZE = 12 * 1024;
constexpr uint32_t RING_MAGIC = 0x534C4F47;

struct Ring {
  uint32_t magic;
  uint32_t total;
  uint32_t check;
  char text[RING_SIZE];
};

__NOINIT_ATTR Ring ring;
std::mutex guard;

uint32_t oldest() {
  return ring.total > RING_SIZE ? ring.total - RING_SIZE : 0;
}

}

void log_ring_begin() {
  std::lock_guard<std::mutex> hold(guard);
  if (ring.magic == RING_MAGIC && ring.check == ~ring.total) return;
  ring.magic = RING_MAGIC;
  ring.total = 0;
  ring.check = ~ring.total;
}

void log_ring_add(const std::string& line) {
  std::lock_guard<std::mutex> hold(guard);
  if (ring.magic != RING_MAGIC) return;
  uint32_t at = ring.total;
  for (char c : line) ring.text[at++ % RING_SIZE] = c == '\n' ? ' ' : c;
  ring.text[at++ % RING_SIZE] = '\n';
  ring.total = at;
  ring.check = ~at;
}

uint32_t log_ring_start() {
  std::lock_guard<std::mutex> hold(guard);
  return oldest();
}

size_t log_ring_read(uint32_t& at, char* out, size_t want) {
  std::lock_guard<std::mutex> hold(guard);
  if (at < oldest()) at = oldest();
  size_t n = 0;
  while (n < want && at < ring.total) out[n++] = ring.text[at++ % RING_SIZE];
  return n;
}

}
