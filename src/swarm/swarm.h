// ============================================================
//  swarm.h — TENGEN Swarm Multi-Node Coordinator (up to 6 nodes)
//  Manages ESP-NOW TGN2 encrypted mesh + legacy TGN1 Ear #2,
//  5 GHz / 2.4 GHz Wi-Fi offloading, and 2D/3D trilateration.
// ============================================================
#pragma once
#include <Arduino.h>
#include "swarm/trilateration.h"

struct SwarmNodeView {
  uint8_t  id;
  bool     paired;
  bool     online;
  bool     legacyTgn1;
  uint8_t  hwType;
  uint8_t  roleMask;
  float    x, y, z;
  float    offsetDb;
  uint8_t  batPct;
  uint8_t  flags;
  int      linkRssi;
  uint32_t pkts;
  uint32_t agoSec;
  char     name[16];
};

struct SwarmTargetDraw {
  uint32_t id;
  float    x, y, z, err;
  uint8_t  nodeMask;
  uint8_t  nodeCount;
  uint8_t  rawType;
  bool     is3d;
  char     name[24];
  char     label[24];
  char     type[16];
};

void swarmBegin();
void swarmStart();
void swarmStop();
bool swarmActive();
void swarmTick(uint32_t now);

void  swarmSetBase(float meters);
float swarmGetBase();
int   swarmGetOffset();
float swarmGetPathLossN();

void     swarmStartPair(uint32_t durationMs = 30000);
uint32_t swarmPairRemSec(uint32_t now);
bool     swarmSetNode(int id, float x, float y, float z, uint8_t roleMask, const char* name);
bool     swarmUnpairNode(int id);
bool     swarmCalibrate(String& out, uint32_t targetId = 0,
                        bool hasRef = false, float refX = 0.0f, float refY = 0.8f, float refZ = 0.65f);

void swarmLocJson(String& out);
void swarmStateJson(String& out, bool includePsk = false);
int  swarmAppendWifiJson(String& out, bool& needComma);

// Snapshot helpers for locator.cpp 320x170 TFT screen
int      swarmGetNodeViews(SwarmNodeView* out, int maxOut, uint32_t now);
int      swarmGetTargets(SwarmTargetDraw* out, int maxOut);
uint16_t swarmMatchedCount();
int      swarmTotalTargets();
int      swarmOnlineCount(uint32_t now);
int      swarmWifi5gCount(uint32_t now);
const char* swarmCalToast(uint32_t now);
