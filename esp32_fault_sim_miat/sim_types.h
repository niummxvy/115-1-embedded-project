// sim_types.h — 共用型別（必須在 Arduino 自動產生的函式原型之前就看得到）
#pragma once
#include <Arduino.h>

#define N_DEV       5
#define QCAP        64
#define SFIFO_CAP   16
#define TOPIC_MAX   40
#define PAYLOAD_MAX 200

// A1 → A2：樣本
struct Sample {
  uint8_t  dev;
  uint32_t seq, ts;
  float    temp, hum;
  bool     stuck, fail;
  int      rssi;
};

// A2 → A3：封包 / 延遲佇列項目
struct Pkt {
  bool     used;
  uint32_t due;
  char     topic[TOPIC_MAX];
  char     payload[PAYLOAD_MAX];
};

// G1：每台虛擬設備的 GRAFCET 狀態
struct G1s {
  bool X10 = 1, X11 = 0, X12 = 0, X13 = 0, X14 = 0;
  uint32_t tLast = 0, period = 3000, seq = 0;
  float temp = 25, hum = 50, baseT = 25, baseH = 50;
  uint16_t stuckLeft = 0;
  bool hold = false;
};
