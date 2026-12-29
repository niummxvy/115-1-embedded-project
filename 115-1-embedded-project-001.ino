// ESP32 Multi-Device IoT Data & Network Fault Simulator
// 需安裝函式庫: PubSubClient, ArduinoJson (v7)
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <rom/crc.h> 

// ====== 設定 ======
const char* WIFI_SSID = "D-Link_DIR-612";
const char* WIFI_PASS = "niummxvy";
const char* MQTT_HOST = "192.168.1.102";
const uint16_t MQTT_PORT = 1883;
const char* TOPIC_CTRL  = "sim/control";   // 下發故障參數
const char* TOPIC_STATS = "sim/stats";     // 統計資訊

#define NUM_DEVICES 5
#define QUEUE_SIZE  24

// ====== 故障參數（可透過 MQTT 即時修改）======
struct FaultCfg {
  float    dropRate       = 0.05;   // 丟包機率
  float    dupRate        = 0.02;   // 重複發送機率
  float    corruptRate    = 0.03;   // 封包損毀機率
  float    sensorFailRate = 0.01;   // 感測器異常值機率
  float    stuckRate      = 0.05;  // 感測器卡死機率
  uint32_t maxDelayMs     = 800;    // 最大隨機延遲（造成亂序）
  float    outageRate     = 0.0;  // 每次迴圈觸發斷網機率
  uint32_t outageMs       = 5000;   // 斷網持續時間
} fault;

// ====== 虛擬設備 ======
struct VDevice {
  char     id[16];
  float    temp, hum;
  uint32_t intervalMs, lastSent, seq;
  bool     stuck;
};
VDevice devs[NUM_DEVICES];

// ====== 延遲發送佇列 ======
struct Pending {
  bool     used;
  uint32_t due;
  char     topic[48];
  char     payload[256];
};
Pending queue[QUEUE_SIZE];

// ====== 統計 ======
struct Stats { uint32_t gen, sent, dropped, dup, corrupt, sensorFail, outages, qFull; } st = {};

WiFiClient   net;
PubSubClient mqtt(net);
uint32_t outageUntil = 0, lastStats = 0;

bool chance(float p) { return (esp_random() / 4294967295.0f) < p; }

// ---------- 佇列 ----------
void enqueue(const char* topic, const char* payload, uint32_t delayMs) {
  for (auto& q : queue) {
    if (!q.used) {
      q.used = true;
      q.due  = millis() + delayMs;
      strlcpy(q.topic, topic, sizeof(q.topic));
      strlcpy(q.payload, payload, sizeof(q.payload));
      return;
    }
  }
  st.qFull++;  // 佇列滿，視同丟包
}

void flushQueue() {
  if (!mqtt.connected()) return;  // 斷網時保留在佇列（模擬離線緩衝）
  uint32_t now = millis();
  for (auto& q : queue) {
    if (q.used && (int32_t)(now - q.due) >= 0) {
      if (mqtt.publish(q.topic, q.payload)) st.sent++;
      q.used = false;
    }
  }
}

// ---------- 數據產生與故障注入 ----------
void buildPayload(VDevice& d, char* out, size_t n) {
  if (!d.stuck) {
    d.temp = constrain(d.temp + random(-50, 51) / 100.0f, -10.0f, 50.0f);
    d.hum  = constrain(d.hum  + random(-100, 101) / 100.0f, 0.0f, 100.0f);
  }
  if (chance(fault.stuckRate)) d.stuck = !d.stuck;  // 卡死/恢復切換

  JsonDocument doc;
  doc["id"]  = d.id;
  doc["seq"] = d.seq++;
  doc["ts"]  = millis();

  if (chance(fault.sensorFailRate)) {            // 感測器異常
    st.sensorFail++;
    switch (random(3)) {
      case 0: doc["temp"] = -999.0;  break;      // 超出範圍
      case 1: doc["temp"] = nullptr; break;      // 缺值
      case 2: doc["temp"] = 1e6;     break;      // 突波
    }
  } else {
    doc["temp"] = roundf(d.temp * 100) / 100;
  }
  doc["hum"]   = roundf(d.hum * 100) / 100;
  doc["stuck"] = d.stuck;
  doc["rssi"]  = WiFi.RSSI();

  size_t len = serializeJson(doc, out, n - 10);
  uint32_t crc = crc32_le(0, (const uint8_t*)out, len);  
  len += snprintf(out + len, n - len, "*%08lX", (unsigned long)crc);


  if (chance(fault.corruptRate) && len > 4) {    // 封包損毀
    st.corrupt++;
    if (random(2)) out[random(len)] ^= (1 << random(8));  // 位元翻轉
    else           out[random(len / 2, len)] = '\0';      // 截斷
  }
}

// ---------- MQTT 控制 ----------
void onMessage(char* topic, byte* payload, unsigned int len) {
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) return;
  fault.dropRate       = doc["drop"]       | fault.dropRate;
  fault.dupRate        = doc["dup"]        | fault.dupRate;
  fault.corruptRate    = doc["corrupt"]    | fault.corruptRate;
  fault.sensorFailRate = doc["sensorFail"] | fault.sensorFailRate;
  fault.stuckRate      = doc["stuck"]      | fault.stuckRate;
  fault.maxDelayMs     = doc["maxDelay"]   | fault.maxDelayMs;
  fault.outageRate     = doc["outage"]     | fault.outageRate;
  fault.outageMs       = doc["outageMs"]   | fault.outageMs;
  if (doc["forceOutage"] | false) outageUntil = 1;  // 立即觸發斷網
  Serial.println("[CTRL] fault config updated");
}

// ---------- 網路管理 ----------
void connectNetwork() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[NET] WiFi connecting to %s", WIFI_SSID);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    uint32_t t = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t < 10000) {
      delay(500); Serial.print(".");
    }
    if (WiFi.status() != WL_CONNECTED) {
      // 1=找不到SSID 4=密碼錯誤 6=已斷線（ESP32 只支援 2.4GHz）
      Serial.printf("\n[NET] WiFi FAILED, status=%d\n", WiFi.status());
      return;
    }
    Serial.printf("\n[NET] WiFi OK, IP=%s RSSI=%d\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  }
  if (!mqtt.connected()) {
    Serial.printf("[NET] MQTT connecting to %s:%u ...\n", MQTT_HOST, MQTT_PORT);
    String cid = "esp32-sim-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    if (mqtt.connect(cid.c_str())) {
      mqtt.subscribe(TOPIC_CTRL);
      Serial.println("[NET] MQTT connected");
    } else {
      // -2=連不到 broker（IP 錯誤、防火牆、broker 沒開）  5=需要帳號密碼
      Serial.printf("[NET] MQTT FAILED, state=%d\n", mqtt.state());
    }
  }
}


void handleOutage() {
  uint32_t now = millis();
  bool trigger = (outageUntil == 1) || (outageUntil == 0 && chance(fault.outageRate));
  if (trigger) {
    st.outages++;
    outageUntil = now + fault.outageMs;
    mqtt.disconnect();
    WiFi.disconnect(true);
    Serial.printf("[FAULT] network outage %lu ms\n", fault.outageMs);
  }
  if (outageUntil > 1 && (int32_t)(now - outageUntil) >= 0) {
    outageUntil = 0;
    Serial.println("[FAULT] outage ended, reconnecting");
  }
  if (outageUntil == 0 && !mqtt.connected()) connectNetwork();
}

void publishStats() {
  if (!mqtt.connected() || millis() - lastStats < 10000) return;
  lastStats = millis();
  char buf[256];
  snprintf(buf, sizeof(buf),
    "{\"gen\":%lu,\"sent\":%lu,\"dropped\":%lu,\"dup\":%lu,\"corrupt\":%lu,"
    "\"sensorFail\":%lu,\"outages\":%lu,\"qFull\":%lu,\"heap\":%lu}",
    st.gen, st.sent, st.dropped, st.dup, st.corrupt,
    st.sensorFail, st.outages, st.qFull, ESP.getFreeHeap());
  mqtt.publish(TOPIC_STATS, buf);
}

// ====== 主程式 ======
void setup() {
  Serial.begin(115200);
  delay(1000);                    // 等序列埠穩定（原生 USB 板子特別需要）
  Serial.println("\n[BOOT] OK");  // 先確認這行看得到，再往下排查

  randomSeed(esp_random());
  for (int i = 0; i < NUM_DEVICES; i++) {
    snprintf(devs[i].id, sizeof(devs[i].id), "dev-%02d", i);
    devs[i].temp       = 20 + random(0, 80) / 10.0f;
    devs[i].hum        = 40 + random(0, 200) / 10.0f;
    devs[i].intervalMs = 1000 + random(0, 4000);   // 每台設備不同週期
    devs[i].lastSent   = 0;
    devs[i].seq        = 0;
    devs[i].stuck      = false;
  }
  WiFi.mode(WIFI_STA);
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMessage);
  mqtt.setBufferSize(512);
  connectNetwork();
}

void loop() {
  handleOutage();
  mqtt.loop();

  uint32_t now = millis();
  for (auto& d : devs) {
    if (now - d.lastSent < d.intervalMs) continue;
    d.lastSent = now;

    char topic[48], payload[256];
    snprintf(topic, sizeof(topic), "sim/devices/%s/telemetry", d.id);
    buildPayload(d, payload, sizeof(payload));
    st.gen++;

    if (chance(fault.dropRate)) { st.dropped++; continue; }   // 丟包
    enqueue(topic, payload, random(0, fault.maxDelayMs + 1)); // 延遲/亂序
    if (chance(fault.dupRate)) {                              // 重複
      st.dup++;
      enqueue(topic, payload, random(0, fault.maxDelayMs + 1));
    }
  }

  flushQueue();
  publishStats();
  delay(5);
}
