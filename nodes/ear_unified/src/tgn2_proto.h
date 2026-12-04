// ============================================================
//  tgn2_proto.h — Shared TGN2 ESP-NOW Swarm protocol structs
// ============================================================
#pragma once
#include <stdint.h>

enum SwarmRole : uint8_t {
  ROLE_BLE     = 0x01,
  ROLE_WIFI_24 = 0x02,
  ROLE_WIFI_5G = 0x04,
  ROLE_HYBRID  = 0x07,
};

enum Tgn2Kind : uint8_t {
  TGN2_PAIR_REQ  = 1,
  TGN2_PAIR_ACK  = 2,
  TGN2_BLE_OBS   = 3,
  TGN2_WIFI_OBS  = 4,
  TGN2_HEARTBEAT = 5,
};

#pragma pack(push, 1)
struct Tgn2Hdr {
  char     magic[4];   // "TGN2"
  uint8_t  kind;
  uint8_t  nodeId;
  uint16_t bootId;
  uint32_t seq;
};

struct Tgn2PairReq {
  Tgn2Hdr hdr;
  uint8_t hwType;
  uint8_t roleMask;
  uint8_t batPct;
  uint8_t flags;
  char    name[16];
};

struct Tgn2PairAck {
  Tgn2Hdr hdr;
  uint8_t targetMac[6];
  uint8_t assignedId;
  uint8_t channel;
  uint8_t roleMask;
  uint8_t reserved;
  uint8_t psk[16];
};

struct Tgn2BleEntry {
  uint8_t mac[6];
  int8_t  rssi;
  uint8_t type;
  int8_t  txPwr;
};

struct Tgn2BlePacket {
  Tgn2Hdr      hdr;
  uint8_t      batPct;
  uint8_t      flags;
  uint8_t      count;    // 0..25
  uint8_t      reserved;
  Tgn2BleEntry entries[25];
};

struct Tgn2WifiEntry {
  uint8_t bssid[6];
  char    ssid[24];
  int8_t  rssi;
  uint8_t ch;
  uint8_t enc;
  uint8_t band;          // 0=2.4GHz, 1=5GHz
};

struct Tgn2WifiPacket {
  Tgn2Hdr       hdr;
  uint8_t       batPct;
  uint8_t       flags;
  uint8_t       count;   // 0..6
  uint8_t       reserved;
  Tgn2WifiEntry entries[6];
};

struct Tgn2Heartbeat {
  Tgn2Hdr  hdr;
  uint8_t  channel;
  uint8_t  active;
  uint16_t matched;
  uint8_t  assignedRole;
  uint8_t  reserved;
};
#pragma pack(pop)
