// PCs: Wake-on-LAN magic packets, plus an ICMP ping to see whether each PC is awake.
// Header-only so the Arduino IDE builds it with the sketch.
//
// Wake: a UDP "magic packet" (6 x 0xFF, then the PC's MAC 16 times) broadcast on port 9,
// both to 255.255.255.255 and to the local subnet's broadcast address.
// Status: one ping session at a time, run by lwIP's own ping task. loop() calls pc::poll() to start
// pings and pc::take() to collect results, so nothing here blocks the web server or Matter.
#pragma once
#include <Arduino.h>
#include <WiFiUdp.h>
#include "esp_netif.h"
#include "lwip/ip_addr.h"
#include "ping/ping_sock.h"

namespace pc {

static const uint16_t WOL_PORT = 9;

// Formats an IPv4 address stored in lwIP order (as IPAddress's uint32_t), e.g. "192.168.1.20".
inline String ipStr(uint32_t ip) {
  if (!ip) return "";
  char b[16];
  snprintf(b, sizeof(b), "%u.%u.%u.%u", (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF), (unsigned)((ip >> 16) & 0xFF),
           (unsigned)(ip >> 24));
  return b;
}

// Parses "a.b.c.d" into lwIP order. Empty string -> 0 (no status checks). Returns false if malformed.
inline bool parseIp(const char *s, uint32_t &out) {
  while (*s == ' ') s++;
  if (!*s) {
    out = 0;
    return true;
  }
  unsigned a, b, c, d;
  char tail;
  if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 || a > 255 || b > 255 || c > 255 || d > 255) return false;
  out = a | (b << 8) | (c << 16) | ((uint32_t)d << 24);
  return out != 0;
}

// Sends the magic packet a few times (UDP is unreliable). Returns false if Wi-Fi isn't up.
inline bool wake(const uint8_t mac[6]) {
  esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  esp_netif_ip_info_t info;
  if (!n || esp_netif_get_ip_info(n, &info) != ESP_OK || !info.ip.addr) return false;
  uint8_t pkt[102];
  memset(pkt, 0xFF, 6);
  for (int k = 0; k < 16; k++) memcpy(pkt + 6 + k * 6, mac, 6);
  const uint32_t dsts[2] = {0xFFFFFFFFUL, (uint32_t)(info.ip.addr | ~info.netmask.addr)};  // global + subnet broadcast
  WiFiUDP udp;
  if (!udp.begin(0)) return false;
  bool sent = false;
  for (int rep = 0; rep < 3; rep++) {
    for (uint32_t dst : dsts) {
      if (udp.beginPacket(IPAddress(dst), WOL_PORT)) {
        udp.write(pkt, sizeof(pkt));
        sent |= udp.endPacket() == 1;
      }
    }
    delay(20);
  }
  udp.stop();
  return sent;
}

// ---- ping ----
struct Result {
  int dev;
  uint32_t ip;
  bool up;
  uint32_t ms;  // round-trip time of a reply
};

static volatile bool busy_ = false;
static volatile uint32_t rtt_ = 0;
static volatile bool haveResult_ = false;
static Result result_;
static int curDev_ = -1;
static uint32_t curIp_ = 0;

inline void onReply_(esp_ping_handle_t h, void *) {
  uint32_t ms = 0;
  esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &ms, sizeof(ms));
  rtt_ = ms;
}

inline void onEnd_(esp_ping_handle_t h, void *) {
  uint32_t replies = 0;
  esp_ping_get_profile(h, ESP_PING_PROF_REPLY, &replies, sizeof(replies));
  result_ = {curDev_, curIp_, replies > 0, rtt_};
  haveResult_ = true;
  esp_ping_delete_session(h);
  busy_ = false;
}

// Starts a ping of `ip` for device `dev`. Returns false if one is already running or it couldn't start.
inline bool ping(int dev, uint32_t ip) {
  if (busy_ || haveResult_ || !ip) return false;
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  IP_SET_TYPE_VAL(cfg.target_addr, IPADDR_TYPE_V4);
  ip_2_ip4(&cfg.target_addr)->addr = ip;
  cfg.count = 3;
  cfg.interval_ms = 500;
  cfg.timeout_ms = 2000;  // ESP32 Wi-Fi power saving can delay replies by a few hundred ms
  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_success = onReply_;
  cbs.on_ping_end = onEnd_;
  esp_ping_handle_t h;
  curDev_ = dev;
  curIp_ = ip;
  rtt_ = 0;
  busy_ = true;
  if (esp_ping_new_session(&cfg, &cbs, &h) != ESP_OK) {
    busy_ = false;
    return false;
  }
  if (esp_ping_start(h) != ESP_OK) {
    esp_ping_delete_session(h);
    busy_ = false;
    return false;
  }
  return true;
}

// Collects a finished ping, if any.
inline bool take(Result &r) {
  if (!haveResult_) return false;
  r = result_;
  haveResult_ = false;
  return true;
}

}  // namespace pc
