#include "wireless.h"

#include <Arduino.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <WebServer.h>

#include <atomic>
#include <string>

#include "log_ring.h"

namespace sniper {

namespace {

constexpr const char* HOSTNAME = "nativebid-sniper";
constexpr const char* USER = "sniper";

WebServer server(80);
Platform* board = nullptr;
std::string secret;
std::string problem;
bool receiving = false;
std::atomic<bool> held{false};
std::atomic<bool> updated{false};

bool allowed() {
  if (server.authenticate(USER, secret.c_str())) return true;
  server.requestAuthentication(DIGEST_AUTH, HOSTNAME);
  return false;
}

void send_status() {
  if (!allowed()) return;
  server.send(200, "text/plain", updated ? "restarting\n" : held ? "bid close\n" : "ready\n");
}

void send_log() {
  if (!allowed()) return;
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/plain; charset=utf-8", "");
  char buf[512];
  uint32_t at = log_ring_start();
  while (size_t n = log_ring_read(at, buf, sizeof buf)) server.sendContent(buf, n);
  server.sendContent("");
}

void fail(const std::string& why) {
  problem = why;
  receiving = false;
  Update.abort();
  board->log("Wireless update failed: " + why);
}

void receive_update() {
  HTTPRaw& raw = server.raw();
  if (raw.status == RAW_START) {
    receiving = false;
    problem = "no firmware received";
    if (server.clientContentLength() == 0 || !server.authenticate(USER, secret.c_str())) return;
    if (held || updated) {
      problem = held ? "a bid is close" : "already restarting";
      return;
    }
    String md5 = server.header("X-MD5");
    if (md5.length() != 32) {
      problem = "checksum missing";
      return;
    }
    if (!Update.begin(server.clientContentLength())) return fail(Update.errorString());
    Update.setMD5(md5.c_str());
    receiving = true;
    board->log("Wireless update started");
  } else if (!receiving) {
    return;
  } else if (raw.status == RAW_WRITE) {
    if (Update.write(raw.buf, raw.currentSize) != raw.currentSize) fail(Update.errorString());
  } else if (raw.status == RAW_ABORTED) {
    fail("transfer cut off");
  } else {
    if (!Update.end()) return fail(Update.errorString());
    receiving = false;
    problem.clear();
    board->log("Wireless update received");
  }
}

void finish_update() {
  if (!allowed()) return;
  if (!problem.empty()) {
    server.send(409, "text/plain", (problem + "\n").c_str());
    return;
  }
  server.send(200, "text/plain", "ok\n");
  updated = true;
}

void serve(void*) {
  for (;;) {
    server.handleClient();
    delay(20);
  }
}

}

void wireless_begin(Platform& platform, const char* password) {
  if (!*password) {
    platform.log("No wireless password saved; wireless updates and logs are off");
    return;
  }
  secret = password;
  board = &platform;
  if (!MDNS.begin(HOSTNAME)) platform.log("Couldn't announce the board's name on the network");
  static const char* wanted[] = {"X-MD5"};
  server.collectHeaders(wanted, 1);
  server.on("/update", HTTP_POST, finish_update, receive_update);
  server.on("/log", HTTP_GET, send_log);
  server.on("/status", HTTP_GET, send_status);
  server.begin();
  if (xTaskCreatePinnedToCore(serve, "wireless", 8192, nullptr, 1, nullptr, 1) != pdPASS) {
    platform.log("Couldn't start wireless updates and logs");
    return;
  }
  platform.log(std::string("Wireless updates and logs are on at ") + HOSTNAME + ".local");
}

void wireless_hold(bool bid_close) { held = bid_close; }

bool wireless_updated() { return updated; }

}
