// ============================================================
//  decoders.h — Runtime loader for declarative OOK/IR/BLE profiles
//  stored under /decoders/*.json on StorageFS (microSD / LittleFS).
// ============================================================
#pragma once
#include <Arduino.h>

void decodersBegin();
int  decodersReload();
void decodersStatusJson(String& o);
