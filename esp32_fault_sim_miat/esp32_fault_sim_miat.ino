// esp32_fault_sim.ino — MIAT 合成版：GRAFCET G0–G5 → C++
// Board: ESP32S3 Dev Module, core 2.0.14, Lib: PubSubClient
// 封包格式與 analyzer.py 相容：<json>*<crc32 8 hex>；stats 不帶 CRC
#include <WiFi.h>
#include <PubSubClient.h>
#include "sim_types.h"

// ================= 組態 =================
const char*    WIFI_SSID = "D-Link_DIR-612";
const char*    WIFI_PASS = "niummxvy";
const char*    MQTT_HOST = "192.168.1.102";
const uint16_t MQTT_PORT = 1883;

/*
#define N_DEV       5
#define QCAP        64
#define SFIFO_CAP   16
#define TOPIC_MAX   40
#define PAYLOAD_MAX 200
*/

struct Params {
  float    pDrop = 0.04f, pDup = 0.02f, pDelay = 0.10f, pCorrupt = 0.03f;
  float    pSensorFail = 0.01f, pStuck = 0.01f, pOutage = 0.5f;
  uint32_t maxDelayMs = 3000, statsMs = 10000, outageCheckMs = 20000;
  uint32_t outageMinMs = 3000, outageMaxMs = 8000;
} P;

struct Stats { uint32_t gen, sent, dropped, dup, corrupt, sensorFail, outages, qFull; } S = {0};

// ================= 共用訊號（GRAFCET 之間的介面 = IDEF0 箭頭） =================
WiFiClient   net;
PubSubClient mqtt(net);
bool     netOnline = false;      // A4 → A1/A3/A5
bool     outageReq = false;      // A5 → A4（斷網觸發）
uint32_t outageMs  = 0;
volatile bool ctrlPending = false;   // MQTT 回呼 → A5
char     ctrlBuf[256];

static inline float rnd() { return (esp_random() >> 8) / 16777216.0f; }

// CRC-32 (IEEE 802.3, reflected)，與 Python zlib.crc32 相同
static uint32_t crc32_ieee(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  while (n--) {
    c ^= *p++;
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}

// ---------- A1 → A2：樣本 FIFO ----------
//struct Sample { uint8_t dev; uint32_t seq, ts; float temp, hum; bool stuck, fail; int rssi; };
Sample  sfifo[SFIFO_CAP];
uint8_t sHead = 0, sTail = 0, sCount = 0;
static bool sPush(const Sample& s) {
  if (sCount >= SFIFO_CAP) return false;
  sfifo[sTail] = s; sTail = (sTail + 1) % SFIFO_CAP; sCount++; return true;
}
static bool sPop(Sample& s) {
  if (!sCount) return false;
  s = sfifo[sHead]; sHead = (sHead + 1) % SFIFO_CAP; sCount--; return true;
}

// ---------- A2 → A3：單一封包槽；A3 內部：延遲佇列 ----------
//struct Pkt { bool used; uint32_t due; char topic[TOPIC_MAX]; char payload[PAYLOAD_MAX]; };
Pkt slot = {};
Pkt dq[QCAP] = {};

static bool qPush(const char* t, const char* p, uint32_t due) {
  for (int i = 0; i < QCAP; i++) if (!dq[i].used) {
    dq[i].used = true; dq[i].due = due;
    strlcpy(dq[i].topic, t, TOPIC_MAX); strlcpy(dq[i].payload, p, PAYLOAD_MAX);
    return true;
  }
  S.qFull++; return false;
}
static int qFindDue(uint32_t now) {         // 找已到期、due 最小的封包
  int best = -1;
  for (int i = 0; i < QCAP; i++)
    if (dq[i].used && (int32_t)(now - dq[i].due) >= 0 &&
        (best < 0 || (int32_t)(dq[i].due - dq[best].due) < 0)) best = i;
  return best;
}

// ================= G1：產生感測數據（A1） =================
/*
struct G1s {
  bool X10 = 1, X11 = 0, X12 = 0, X13 = 0, X14 = 0;
  uint32_t tLast = 0, period = 3000, seq = 0;
  float temp = 25, hum = 50, baseT = 25, baseH = 50;
  uint16_t stuckLeft = 0; bool hold = false;
} g1[N_DEV];
*/
G1s g1[N_DEV];

void G1_scan(G1s& g, uint8_t id) {
  uint32_t now = millis();
  // ---- 轉移 ----
  if      (g.X10 && now - g.tLast >= g.period) { g.X10 = 0; g.X11 = 1; g.tLast = now; } // R10
  else if (g.X11 && g.stuckLeft > 0)           { g.X11 = 0; g.X12 = 1; }               // R11a  Div-OR
  else if (g.X11 && g.stuckLeft == 0)          { g.X11 = 0; g.X13 = 1; }               // R11b
  else if (g.X12)                              { g.X12 = 0; g.X14 = 1; }               // Conv-OR
  else if (g.X13)                              { g.X13 = 0; g.X14 = 1; }
  else if (g.X14)                              { g.X14 = 0; g.X10 = 1; }               // R14=1
  // ---- 動作 A = X ----
  if (g.X11) { if (g.stuckLeft == 0 && rnd() < P.pStuck) g.stuckLeft = 8 + esp_random() % 13; }
  if (g.X12) { g.stuckLeft--; g.hold = true; }                       // 數值保持不變
  if (g.X13) {
    g.hold = false;
    g.temp = constrain(g.temp + (rnd() - 0.5f) * 0.8f, g.baseT - 5, g.baseT + 5);
    g.hum  = constrain(g.hum  + (rnd() - 0.5f) * 1.2f, g.baseH - 10, g.baseH + 10);
  }
  if (g.X14) {
    Sample s = { id, g.seq, now, g.temp, g.hum, g.hold, false, netOnline ? (int)WiFi.RSSI() : 0 };
    if (sPush(s)) { g.seq++; S.gen++; }
  }
}

// ================= G2：注入故障（A2） =================
struct G2s {
  bool X20 = 1, X21 = 0, X22 = 0, X23 = 0, X24 = 0, X25 = 0;
  bool corrupt = false; Sample cur; char body[160]; char out[PAYLOAD_MAX];
} g2;

void G2_scan() {
  // ---- 轉移 ----
  if      (g2.X20 && sCount > 0 && !slot.used) { g2.X20 = 0; g2.X21 = 1; }   // R20
  else if (g2.X21)                { g2.X21 = 0; g2.X22 = 1; }                 // R21=1
  else if (g2.X22 &&  g2.corrupt) { g2.X22 = 0; g2.X23 = 1; }                 // R22a Div-OR
  else if (g2.X22 && !g2.corrupt) { g2.X22 = 0; g2.X24 = 1; }                 // R22b
  else if (g2.X23)                { g2.X23 = 0; g2.X25 = 1; }                 // Conv-OR
  else if (g2.X24)                { g2.X24 = 0; g2.X25 = 1; }
  else if (g2.X25)                { g2.X25 = 0; g2.X20 = 1; }                 // R25=1
  // ---- 動作 ----
  if (g2.X21) {                                   // A21 感測故障
    sPop(g2.cur);
    g2.cur.fail = rnd() < P.pSensorFail;
    if (g2.cur.fail) S.sensorFail++;
  }
  if (g2.X22) {                                   // A22 編碼 + CRC
    const Sample& c = g2.cur; char tb[16];
    if (c.fail) strcpy(tb, (esp_random() & 1) ? "null" : "-999");
    else        snprintf(tb, sizeof tb, "%.2f", c.temp);
    int n = snprintf(g2.body, sizeof g2.body,
      "{\"id\":\"dev-%02u\",\"seq\":%lu,\"ts\":%lu,\"temp\":%s,\"hum\":%.2f,\"stuck\":%s,\"rssi\":%d}",
      c.dev, (unsigned long)c.seq, (unsigned long)c.ts, tb, c.hum, c.stuck ? "true" : "false", c.rssi);
    uint32_t crc = crc32_ieee((const uint8_t*)g2.body, n);
    snprintf(g2.out, sizeof g2.out, "%s*%08lx", g2.body, (unsigned long)crc);
    g2.corrupt = rnd() < P.pCorrupt;
  }
  if (g2.X23) {                                   // A23 封包損毀（在 CRC 之後才改，所以收端驗得出來）
    size_t bl = strlen(g2.body);
    if (esp_random() & 1) g2.out[10 + esp_random() % (bl - 10)] = '\0';   // 截斷
    else {
      size_t pos = 1 + esp_random() % (bl - 1); char ch;
      do { ch = 33 + esp_random() % 94; } while (ch == g2.out[pos] || ch == '*');
      g2.out[pos] = ch;                                                     // 換掉一個位元組
    }
    S.corrupt++;
  }
  if (g2.X25) {                                   // 交給 A3
    snprintf(slot.topic, TOPIC_MAX, "sim/devices/dev-%02u/telemetry", g2.cur.dev);
    strlcpy(slot.payload, g2.out, PAYLOAD_MAX);
    slot.used = true;
  }
}

// ================= G3：排程延遲發送（A3） =================
struct G3s { bool X30 = 1, X31 = 0, X32 = 0, X33 = 0, X34 = 0; bool drop = false; int dueIdx = -1; } g3;

void G3_scan() {
  uint32_t now = millis();
  int due = qFindDue(now);
  // ---- 轉移 ----
  if      (g3.X30 && slot.used)              { g3.X30 = 0; g3.X31 = 1; }                 // R30a
  else if (g3.X30 && netOnline && due >= 0)  { g3.X30 = 0; g3.X34 = 1; g3.dueIdx = due; } // R30b
  else if (g3.X31 &&  g3.drop)               { g3.X31 = 0; g3.X32 = 1; }                 // R31a
  else if (g3.X31 && !g3.drop)               { g3.X31 = 0; g3.X33 = 1; }                 // R31b
  else if (g3.X32)                           { g3.X32 = 0; g3.X30 = 1; }                 // Conv-OR
  else if (g3.X33)                           { g3.X33 = 0; g3.X30 = 1; }
  else if (g3.X34)                           { g3.X34 = 0; g3.X30 = 1; }
  // ---- 動作 ----
  if (g3.X31) g3.drop = rnd() < P.pDrop;
  if (g3.X32) { S.dropped++; slot.used = false; }
  if (g3.X33) {
    uint32_t d = (P.maxDelayMs && rnd() < P.pDelay) ? esp_random() % P.maxDelayMs : 0;
    qPush(slot.topic, slot.payload, now + d);
    if (rnd() < P.pDup) { S.dup++; qPush(slot.topic, slot.payload, now + d + 50 + esp_random() % 500); }
    slot.used = false;
  }
  if (g3.X34) {
    Pkt& q = dq[g3.dueIdx];
    if (q.used && mqtt.publish(q.topic, q.payload)) { S.sent++; q.used = false; }
  }
}

// ================= G4：管理網路連線（A4） =================
struct G4s { bool X40 = 1, X41 = 0, X42 = 0, X43 = 0, X44 = 0, X45 = 0, X46 = 0; uint32_t t = 0; bool mqttOk = false; } g4;

void G4_scan() {
  uint32_t now = millis();
  bool wifiUp = WiFi.status() == WL_CONNECTED;
  // ---- 轉移 ----
  if      (g4.X40)                          { g4.X40 = 0; g4.X41 = 1; g4.t = now; }   // R40=1
  else if (g4.X41 && wifiUp)                { g4.X41 = 0; g4.X42 = 1; }               // R41a
  else if (g4.X41 && now - g4.t > 15000)    { g4.X41 = 0; g4.X40 = 1; }               // R41b
  else if (g4.X42 &&  g4.mqttOk)            { g4.X42 = 0; g4.X43 = 1; }               // R42a
  else if (g4.X42 && !g4.mqttOk)            { g4.X42 = 0; g4.X44 = 1; g4.t = now; }   // R42b
  else if (g4.X44 && !wifiUp)               { g4.X44 = 0; g4.X40 = 1; }
  else if (g4.X44 && now - g4.t >= 2000)    { g4.X44 = 0; g4.X42 = 1; }
  else if (g4.X43 && outageReq)             { g4.X43 = 0; g4.X45 = 1; }               // R43a
  else if (g4.X43 && !wifiUp)               { g4.X43 = 0; g4.X40 = 1; }               // R43b
  else if (g4.X43 && !mqtt.connected())     { g4.X43 = 0; g4.X42 = 1; }               // R43c
  else if (g4.X45)                          { g4.X45 = 0; g4.X46 = 1; g4.t = now; }   // R45=1
  else if (g4.X46 && now - g4.t >= outageMs){ g4.X46 = 0; g4.X40 = 1;
                                              Serial.println("[FAULT] outage ended, reconnecting"); }
  // ---- 動作 ----
  if (g4.X40) {
    Serial.printf("[NET] WiFi connecting to %s\n", WIFI_SSID);
    WiFi.disconnect(); WiFi.mode(WIFI_STA); WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
  if (g4.X42) {
    Serial.printf("[NET] WiFi OK, IP=%s RSSI=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    Serial.printf("[NET] MQTT connecting to %s:%u ...\n", MQTT_HOST, MQTT_PORT);
    char cid[32]; snprintf(cid, sizeof cid, "esp32sim-%08lx", (unsigned long)(ESP.getEfuseMac() & 0xFFFFFFFF));
    g4.mqttOk = mqtt.connect(cid);
    if (g4.mqttOk) { mqtt.subscribe("sim/control"); Serial.println("[NET] MQTT connected"); }
    else Serial.printf("[NET] MQTT FAILED, state=%d\n", mqtt.state());
  }
  if (g4.X43) mqtt.loop();
  if (g4.X45) {
    Serial.printf("[FAULT] network outage %lu ms\n", (unsigned long)outageMs);
    outageReq = false; S.outages++;
    mqtt.disconnect(); WiFi.disconnect();
  }
  netOnline = g4.X43 && mqtt.connected();          // A = X
}

// ================= G5：處理控制與統計（A5） =================
struct G5s { bool X50 = 1, X51 = 0, X52 = 0, X53 = 0; uint32_t tStats = 0, tOut = 0; } g5;

static void ctrlFloat(const char* js, const char* key, float& v) {
  char pat[24]; snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(js, pat); if (p) v = atof(p + strlen(pat));
}
static void ctrlU32(const char* js, const char* key, uint32_t& v) {
  char pat[24]; snprintf(pat, sizeof pat, "\"%s\":", key);
  const char* p = strstr(js, pat); if (p) v = strtoul(p + strlen(pat), nullptr, 10);
}

void mqttCallback(char* topic, byte* payload, unsigned int len) {
  if (strcmp(topic, "sim/control") != 0) return;
  len = min(len, (unsigned int)sizeof(ctrlBuf) - 1);
  memcpy(ctrlBuf, payload, len); ctrlBuf[len] = '\0';
  ctrlPending = true;
}

void G5_scan() {
  uint32_t now = millis();
  // ---- 轉移 ----
  if      (g5.X50 && ctrlPending)                       { g5.X50 = 0; g5.X51 = 1; }                  // R50a
  else if (g5.X50 && now - g5.tStats >= P.statsMs)      { g5.X50 = 0; g5.X52 = 1; g5.tStats = now; } // R50b
  else if (g5.X50 && now - g5.tOut >= P.outageCheckMs)  { g5.X50 = 0; g5.X53 = 1; g5.tOut = now; }   // R50c
  else if (g5.X51) { g5.X51 = 0; g5.X50 = 1; }                                                       // Conv-OR
  else if (g5.X52) { g5.X52 = 0; g5.X50 = 1; }
  else if (g5.X53) { g5.X53 = 0; g5.X50 = 1; }
  // ---- 動作 ----
  if (g5.X51) {
    ctrlFloat(ctrlBuf, "pDrop", P.pDrop);   ctrlFloat(ctrlBuf, "pDup", P.pDup);
    ctrlFloat(ctrlBuf, "pDelay", P.pDelay); ctrlFloat(ctrlBuf, "pCorrupt", P.pCorrupt);
    ctrlFloat(ctrlBuf, "pSensorFail", P.pSensorFail); ctrlFloat(ctrlBuf, "pStuck", P.pStuck);
    ctrlFloat(ctrlBuf, "pOutage", P.pOutage);
    ctrlU32(ctrlBuf, "maxDelayMs", P.maxDelayMs); ctrlU32(ctrlBuf, "statsMs", P.statsMs);
    ctrlU32(ctrlBuf, "outageCheckMs", P.outageCheckMs);
    ctrlPending = false;
    Serial.printf("[CTRL] applied: %s\n", ctrlBuf);
  }
  if (g5.X52) {
    char js[200];
    snprintf(js, sizeof js,
      "{\"gen\":%lu,\"sent\":%lu,\"dropped\":%lu,\"dup\":%lu,\"corrupt\":%lu,"
      "\"sensorFail\":%lu,\"outages\":%lu,\"qFull\":%lu,\"heap\":%lu}",
      (unsigned long)S.gen, (unsigned long)S.sent, (unsigned long)S.dropped, (unsigned long)S.dup,
      (unsigned long)S.corrupt, (unsigned long)S.sensorFail, (unsigned long)S.outages,
      (unsigned long)S.qFull, (unsigned long)ESP.getFreeHeap());
    Serial.printf("[STATS] %s\n", js);
    if (netOnline) mqtt.publish("sim/stats", js);
  }
  if (g5.X53 && netOnline && !outageReq && rnd() < P.pOutage) {
    outageMs  = P.outageMinMs + esp_random() % (P.outageMaxMs - P.outageMinMs + 1);
    outageReq = true;                                   // → G4 R43a
  }
}

// ================= G0：系統（A0） =================
struct G0s { bool X00 = 1, X01 = 0; } g0;

void setup() {
  if (g0.X00) {                                         // X00 INIT
    Serial.begin(115200); delay(1500);
    const uint32_t per[N_DEV] = {2000, 3000, 3000, 4500, 4000};
    const float bT[N_DEV] = {20, 26, 29, 28, 25}, bH[N_DEV] = {50, 38, 51, 54, 52};
    for (int i = 0; i < N_DEV; i++) {
      g1[i].period = per[i]; g1[i].baseT = g1[i].temp = bT[i]; g1[i].baseH = g1[i].hum = bH[i];
      g1[i].tLast = millis() + i * 137;                 // 錯開各設備的取樣時間
    }
    mqtt.setServer(MQTT_HOST, MQTT_PORT);
    mqtt.setBufferSize(512);
    mqtt.setCallback(mqttCallback);
    Serial.println("[SYS] MIAT fault simulator start");
  }
  if (g0.X00) { g0.X00 = 0; g0.X01 = 1; }               // R00=1 → Divergence AND
}

void loop() {
  if (g0.X01) {                                         // G1..G5 同時活動
    G5_scan();
    G4_scan();
    for (uint8_t i = 0; i < N_DEV; i++) G1_scan(g1[i], i);
    G2_scan();
    G3_scan();
  }
  delay(1);                                             // 掃描週期約 1 ms
}
