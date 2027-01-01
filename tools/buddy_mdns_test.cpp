// Host-side test for the mDNS announcement strings (tray detection).
//
//   g++ -std=c++17 -O1 -I esp32_gadget tools/buddy_mdns_test.cpp -o /tmp/bmt && /tmp/bmt

#include <cstdio>
#include <cstring>

#include "buddy_mdns.h"

static int g_failures = 0;

static void check(const char *what, bool ok) {
  if (!ok) {
    printf("FAIL %s\n", what);
    g_failures++;
  } else {
    printf("ok   %s\n", what);
  }
}

int main() {
  const uint8_t mac[6] = {0x3C, 0x61, 0x05, 0x3F, 0x2A, 0x9C};

  char host[40] = "";
  buddyMdnsHost(mac, host, sizeof(host));
  check("the host name carries the last three MAC bytes",
        strcmp(host, "espbuddy-3f2a9c") == 0);

  char macTxt[16] = "";
  buddyMdnsMacTxt(mac, macTxt, sizeof(macTxt));
  check("the TXT mac is uppercase AA:BB:CC of the same bytes",
        strcmp(macTxt, "3F:2A:9C") == 0);

  char name[48] = "";
  buddyMdnsNameTxt("ESP32-GADGET-3F2A9C", name, sizeof(name));
  check("the TXT name is the access point name", strcmp(name, "ESP32-GADGET-3F2A9C") == 0);
  buddyMdnsNameTxt("", name, sizeof(name));
  check("an empty name falls back to ESP32-GADGET", strcmp(name, "ESP32-GADGET") == 0);
  buddyMdnsNameTxt(nullptr, name, sizeof(name));
  check("a missing name falls back too", strcmp(name, "ESP32-GADGET") == 0);

  char small[8] = "";
  buddyMdnsHost(mac, small, sizeof(small));
  check("a short buffer truncates without overflow", small[sizeof(small) - 1] == '\0');
  buddyMdnsMacTxt(nullptr, macTxt, sizeof(macTxt));
  check("a missing MAC does not dereference", strcmp(macTxt, "00:00:00") == 0);

  printf(g_failures == 0 ? "OK\n" : "FAILED\n");
  return g_failures == 0 ? 0 : 1;
}
