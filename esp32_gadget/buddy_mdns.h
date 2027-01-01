// mDNS announcement for the tray app's discovery.
//
// The tray app finds the board by querying `_espbuddy._tcp` on the local network
// instead of asking the owner to type the IPv4. The device answers with its
// hostname (`espbuddy-xxxxxx`, unique per board), the port 80 and two TXT
// records: `name` (the access point name, e.g. ESP32-GADGET-3F2A9C) and `mac`
// (the last three bytes of the factory MAC, uppercase, AA:BB:CC).
//
// This header is pure so the host tests can pin the exact strings the board
// advertises; `net.cpp` is the only caller and talks to ESPmDNS.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define BUDDY_MDNS_SERVICE "espbuddy"
#define BUDDY_MDNS_PROTO "tcp"
#define BUDDY_MDNS_PORT 80
#define BUDDY_MDNS_FALLBACK_NAME "ESP32-GADGET"

// Hostname: `espbuddy-xxxxxx` from the last three MAC bytes, lowercase. Lowercase
// because DNS labels are case-insensitive and some resolvers echo them back as
// written; keeping one form avoids two names for the same board.
static inline void buddyMdnsHost(const uint8_t mac[6], char *out, size_t cap) {
  if (!out || cap == 0) return;
  if (!mac) {
    snprintf(out, cap, "espbuddy");
    return;
  }
  snprintf(out, cap, "espbuddy-%02x%02x%02x", mac[3], mac[4], mac[5]);
}

// TXT `mac`: the last three MAC bytes as AA:BB:CC — the same three hex digits
// that name the default access point, so the row the owner sees matches both.
static inline void buddyMdnsMacTxt(const uint8_t mac[6], char *out, size_t cap) {
  if (!out || cap == 0) return;
  if (!mac) {
    snprintf(out, cap, "00:00:00");
    return;
  }
  snprintf(out, cap, "%02X:%02X:%02X", mac[3], mac[4], mac[5]);
}

// TXT `name`: the access point name the owner already reads on the glass, with a
// stable fallback when the settings are not loaded yet.
static inline void buddyMdnsNameTxt(const char *apSsid, char *out, size_t cap) {
  if (!out || cap == 0) return;
  if (!apSsid || !apSsid[0]) {
    snprintf(out, cap, "%s", BUDDY_MDNS_FALLBACK_NAME);
    return;
  }
  snprintf(out, cap, "%s", apSsid);
}
