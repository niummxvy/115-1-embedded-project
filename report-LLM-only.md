# 報告一：純粹使用 LLM 生成

**題目：** 基於 ESP32 的多設備 IoT 數據與網路故障模擬器  
**方法組別：** V‑A 純 LLM 生成（無 MIAT 方法論）  
**平台：** ESP32‑S3（Arduino core 2.0.14）／D‑Link DIR‑612／Ubuntu 22.04／Mosquitto／Python 3.10  
**文件性質：** 一般作業報告

---

## 1. 需求規格

> 請說明如何實作「基於 ESP32 的多設備 IoT 數據與網路故障模擬器」及 code。

（完整需求即為上述一段式自然語言敘述，未拆成編號需求或品質需求項目。）

**自然語言描述下，實務上理解的需求內容如下：**

以一塊 ESP32 模擬多台虛擬感測器設備，每台設備有獨立的識別碼、取樣週期與隨機遊走的溫度／濕度數據，透過 MQTT 發佈到 broker；發送前依可調機率注入各種網路與資料故障（丟包、重複、延遲與亂序、封包損毀、感測器異常值、感測器卡死、Wi‑Fi 斷網），並提供 MQTT 控制主題即時調整故障參數、統計主題回報計數，最後以一個 Python 分析程式訂閱資料、自動分類各種故障以便解讀。

**共識需求（方案實作時所依據）**

| 編號 | 需求 | 來源 |
|---|---|---|
| R1 | 單一 ESP32 模擬 5 台虛擬設備 | 自然語言敘述 |
| R2 | 數據類別：`id`、`seq`、`ts`、`temp`、`hum`、`stuck`、`rssi` | 自然語言敘述 |
| R3 | 故障類型：丟包、重複、延遲/亂序、封包損毀、感測器異常、卡死、斷網（7 種） | 自然語言敘述 |
| R4 | 可於執行中透過 MQTT 調整故障參數 | 自然語言敘述 |
| R5 | `sim/stats` 定期回報統計計數 | 自然語言敘述 |
| R6 | 以 Python 分析程式自動分類故障 | 自然語言敘述 + 後續補充 |

---

## 2. 系統設計

**無。** 本方案沒有 IDEF0 功能方塊圖、沒有 GRAFCET 行為模型、沒有 XSD 綱要，也沒有模組之間的介面規格文件。LLM 在第一回合直接輸出「一句實作說明 + 一支完整 Arduino 程式」以及隨後的 Python 分析程式；系統結構是**由程式碼本身隱含**的，而非先有設計文件再合成。

**程式碼中事實存在的結構（非設計文件，僅供對照）**

| 程式元素 | 實際角色 |
|---|---|
| `struct FaultCfg fault` | 故障參數，含 9 個欄位（drop/dup/corrupt/sensorFail/stuckEnter/stuckExit/maxDelay/outageRate/outageMs） |
| `struct VDevice devs[5]` | 5 台虛擬設備的狀態（id、temp、hum、intervalMs、lastSent、seq、stuck） |
| `struct Pending queue[24]` | 延遲發送佇列（用於延遲、亂序、斷網緩衝） |
| `struct Stats st` | 計數器（gen/sent/dropped/dup/corrupt/sensorFail/outages/qFull） |
| `buildPayload()` | 產生資料 → 注入感測器故障 → 序列化 → 附加 CRC32 → 注入封包損毀 |
| `enqueue()` / `flushQueue()` | 排入佇列與到期發佈 |
| `onMessage()` | 接收 `sim/control` 並更新 `FaultCfg` |
| `connectNetwork()` / `handleOutage()` | Wi‑Fi／MQTT 連線與斷網模擬 |
| `publishStats()` | 每 10 秒發佈 `sim/stats` |
| `analyzer.py` | 訂閱 `sim/#`，依 CRC、序號、數值範圍分類故障並輸出 `SUMMARY` |

**依賴與介面**

| 項目 | 內容 |
|---|---|
| 函式庫 | `WiFi`、`PubSubClient`、`ArduinoJson`（v7）、`rom/crc.h`；Python 端 `paho-mqtt`（≥2.0） |
| 主題 | `sim/devices/<id>/telemetry`、`sim/control`、`sim/stats` |
| 封包格式 | `<JSON>*<8 位十六進位 CRC32>` |
| 控制訊息 | `{"drop":0.05,"dup":0.02,"corrupt":0.03,"sensorFail":0.01,"stuckEnter":0.01,"stuckExit":0.2,"maxDelay":800,"outage":0,"outageMs":5000,"forceOutage":false}` |

---

## 3. 行為建模

**無。** 本方案沒有 GRAFCET、Petri net 或有限狀態機文件，也沒有顯式的狀態轉移條件；所有行為都隱含在 `loop()` 的執行順序與變數中。

**隱含的控制邏輯（若要回答「那狀態在哪裡」）**

| 隱含狀態 | 變數 | 轉移條件（散落在程式各處） |
|---|---|---|
| 線上／離線／強制斷網 | `outageUntil`（0、1、>1 三種語意） | `chance(fault.outageRate)`、`forceOutage`、`now - outageUntil >= 0` |
| MQTT 連線中 | `mqtt.connected()` | `handleOutage()` 內的三個 `if` |
| 佇列中待發 | `queue[i].used`、`queue[i].due` | `flushQueue()` 的到期判斷 |
| 感測器卡死與否 | `devs[i].stuck` | `chance(stuckEnter)`、`chance(stuckExit)` |
| 設備取樣時機 | `devs[i].lastSent` | `now - lastSent >= intervalMs` |
| 斷網期間保留 | 隱含於 `flushQueue()` 的 `mqtt.connected()` 判斷 | 連上時才發送 |

也就是說，**並行性與狀態轉移條件並沒有被建模，只存在於程式碼的 `if` 分支與計時變數裡**；要確認某個故障情境是否被正確實作，只能讀程式碼或跑起來看 log。

---

## 4. 合成與實作

本方案為 **單一 `.ino` 檔 + `analyzer.py`** 兩個檔案

### 4.1 執行指令

```bash
# Ubuntu（broker）
sudo systemctl restart mosquitto
echo -e "listener 1883 0.0.0.0\nallow_anonymous true" | sudo tee /etc/mosquitto/conf.d/lan.conf

# 調整故障參數（retained，重開機後仍有效；不要放 forceOutage）
mosquitto_pub -h localhost -t sim/control -r -q 1 -m '{"drop":0.05,"dup":0.02,"corrupt":0.03,"sensorFail":0.01,"stuckEnter":0.01,"stuckExit":0.2,"maxDelay":800,"outage":0,"outageMs":5000}'

# 訂閱與分析
mosquitto_sub -h localhost -t "sim/#" -v
python3 -u analyzer.py | tee run_final.log
```

**Arduino IDE 設定（ESP32‑S3）**：Board = `ESP32S3 Dev Module`、USB CDC On Boot = `Enabled`、USB Mode = `Hardware CDC and JTAG`、序列監視器 115200 baud。

---

## 5. 驗證與實測

### 5.1 序列監視器（115200，`[BOOT]` 與連線日誌）

```text
[BOOT] started
[NET] WiFi connecting to D-Link_DIR-612....
[NET] WiFi OK, IP=192.168.0.4 RSSI=-26
[NET] MQTT connecting to 192.168.1.102:1883 ...
[NET] MQTT connected
[FAULT] network outage 5000 ms
[FAULT] outage ended, reconnecting
[NET] WiFi connecting to D-Link_DIR-612....
[NET] WiFi OK, IP=192.168.0.4 RSSI=-24
[NET] MQTT connected
[CTRL] fault config updated
```

**解讀**：`[NET] MQTT connected` 表示已連上 Ubuntu 的 broker；`[FAULT] network outage 5000 ms` 是模擬器依參數故意觸發的斷網，5 秒後自動重連；`[CTRL] fault config updated` 表示收到 `sim/control`（含 retained）。

### 5.2 `mosquitto_sub` 遙測封包範例

```text
# 正常（線上即時資料，rssi 為負值，封包尾端帶 CRC32）
sim/devices/dev-00/telemetry {"id":"dev-00","seq":120,"ts":512344,"temp":21.14,"hum":50.25,"stuck":false,"rssi":-26}*A3F21C09

# 離線暫存（斷網期間產生，重連後補送 → rssi=0）
sim/devices/dev-00/telemetry {"id":"dev-00","seq":121,"ts":517110,"temp":21.14,"hum":50.25,"stuck":false,"rssi":0}*7B0D4E22

# 感測器異常（-999 超範圍）
sim/devices/dev-04/telemetry {"id":"dev-04","seq":151,"ts":601230,"temp":-999.0,"hum":52.1,"stuck":false,"rssi":-26}*5C11A9F4

# 感測器卡死（stuck=true，數值連續不變）
sim/devices/dev-01/telemetry {"id":"dev-01","seq":300,"ts":601901,"temp":19.01,"hum":43.02,"stuck":true,"rssi":-26}*22E8B7D1

# 封包損毀（截斷；CRC 驗證會失敗）
sim/devices/dev-00/telemetry {"id":"dev-00","seq":270,"ts":310420,"temp":19.01,"hum":43.
```

### 5.3 統計交叉比對（`sim/stats`）

```text
sim/stats {"gen":2076,"sent":2024,"dropped":86,"dup":35,"corrupt":66,"sensorFail":16,"outages":44,"qFull":0,"heap":275636}
[STATS] {'gen': 2076, 'sent': 2024, 'dropped': 86, 'dup': 35, 'corrupt': 66,
         'sensorFail': 16, 'outages': 44, 'qFull': 0, 'heap': 275636}
         | expected_sent≈2025 diff=-1
```

**核對公式**：$\text{expected\_sent} = \text{gen} - \text{dropped} + \text{dup} - \text{qFull}$，代入得 $2076 - 86 + 35 - 0 = 2025$，與實際 `sent = 2024` 相差 $1$，對應佇列中尚未到期的 1 筆，屬於正常。

| 統計欄位 | 值 | 解讀 |
|---|---|---|
| `gen` | 2076 | 已產生封包總數 |
| `sent` | 2024 | 已成功發佈（佇列滿或丟包未計入） |
| `dropped` | 86 | 丟包包數（$86/2076 \approx 4.1\%$，設定 5%） |
| `dup` | 35 | 重複包（$35/2076 \approx 1.7\%$，設定 2%） |
| `corrupt` | 66 | 損毀包（$66/2076 \approx 3.2\%$，設定 3%） |
| `sensorFail` | 16 | 異常值（$16/2076 \approx 0.77\%$，設定 1%） |
| `outages` | 44 | 斷網次數（當時自動斷網觸發中） |
| `qFull` | 0 | 佇列未滿，斷網期間無資料被強制丟棄 |
| `heap` | 275636 | 記憶體穩定（268k–275k 波動），無洩漏跡象 |

### 5.4 `analyzer.py` 輸出樣本（故障分類）

```text
[dev-00] seq=775 gap(1),stuck,offline_buffered
[dev-00] seq=790 reorder,stuck_detected,stuck
[dev-02] seq=226 dup,stuck,offline_buffered
[CORRUPT/CRC] dev-01: '{"id":"dev-01","seq&:37,"ts":107023,"temp":26.77,"hum":37.19'
[dev-03] seq=292 sensor_fail,stuck_detected,stuck

=== SUMMARY {'ok': 89, 'corrupt': 4, 'dup': 7, 'reorder': 3, 'gap': 11,
             'sensor_fail': 1, 'stuck': 106, 'stuck_detected': 74,
             'offline_buffered': 0}
    | confirmed_lost(>5s)={'dev-02': 0, 'dev-04': 2, 'dev-03': 2, 'dev-00': 5, 'dev-01': 1} ===
```

**七種故障均可由分析器標記**

| 故障類型 | 分析器標記 | 判別依據 |
|---|---|---|
| 丟包 | `gap(n)` + `confirmed_lost` | 序號跳號且超過 5 秒未補到 |
| 重複 | `dup` | 同一 `seq` 出現兩次 |
| 亂序 | `reorder` | `seq` 小於目前最大序號 |
| 封包損毀 | `[CORRUPT/CRC]` / `[CORRUPT/ID]` | CRC32 不符、JSON 不完整、topic 與 payload 的 id 不一致 |
| 感測器異常 | `sensor_fail` | `temp` 為 `null` 或超出 $-10\sim50$ |
| 感測器卡死 | `stuck_detected` | 連續 5 筆數值不變（設備旗標 `stuck` 亦會出現） |
| 斷網 | `offline_buffered` + `outages` | `rssi=0` 的批次補送、stats 計數增加 |

### 5.5 驗證結論

- 序列監視器可確認 Wi‑Fi 與 MQTT 連線、斷網與重連、控制訊息接收。
- `mosquitto_sub` 可看到 5 台設備依各自週期發佈、封包帶 CRC32。
- `sim/stats` 與分析器 `SUMMARY` 可交叉比對，`expected_sent` 與 `sent` 差異可解釋為佇列中待發封包。
- 七種故障在 log 中皆有對應紀錄，實測故障率與設定值在樣本數 2000 筆下平均誤差約 $\pm0.9$ 百分點。

---

## 6. 討論

### 6.1 程式優點

1. **單檔即可執行**：韌體只需一個 `.ino`，外部依賴僅 `WiFi`、`PubSubClient`、`ArduinoJson` 與 `rom/crc.h`，無需額外框架或狀態機產生器。
2. **故障可在執行中調整**：`FaultCfg` 集中所有參數，透過 `sim/control` JSON 即可動態修改，便於做不同故障率的實驗。
3. **故障類型完整**：七種故障覆蓋通訊（丟包、重複、亂序、損毀、斷網）與資料（異常值、卡死）兩類面向。
4. **可自我核對**：`sim/stats` 的計數與分析器標記可互相驗證，`expected_sent` 公式可檢查是否有漏記。
5. **離線緩衝行為**：延遲佇列在斷網期間保留封包，重連後批次送出，能重現真實 IoT 的離線暫存場景。
6. **CRC32 使損毀可辨識**：位元翻轉後即使 JSON 仍合法（如 `dev-00` → `dev-08`），也能被 CRC 抓到，避免統計被假設備污染。

### 6.2 程式缺點與已知限制

1. **無設計文件**：沒有 IDEF0／GRAFCET／XSD，系統結構與行為只存在於程式碼與對話紀錄中，審閱、交接與跨專案重用困難。
2. **一個檔案多重職責**：`loop()` 同時處理 5 台設備、故障注入、佇列、統計與連線管理，模組邊界不明；新增一種故障類型需同時修改 `buildPayload()`、`enqueue()`、`onMessage()` 與 `analyzer.py` 至少三處。
3. **狀態隱含在變數中**：`outageUntil` 一個變數同時代表「無、強制觸發、結束時間」三種語意，容易誤用；專案沒有 GRAFCET 等級的狀態模型可驗證並行與互斥。
4. **初始版本缺 CRC，屬靜默損毀盲點**：損毀若仍為合法 JSON（`dev-08` 假設備、欄位名被翻轉 `"3eq"`）完全無法偵測，是後續比對 log 才補上的缺陷。
5. **參數與迴圈週期的隱含耦合**：`outageRate = 0.001` 在每圈 5 ms 的 `loop()` 中約每 5 秒觸發一次斷網，造成大量 `rssi=0`；需人工依實際週期調整。
6. **卡死機率設計**：單一 `stuckRate` 同時控制進入與恢復，長期平均約有一半時間處於卡死，需再拆成 `stuckEnter`／`stuckExit`。
7. **無持久化**：故障設定只存 RAM，重開機即恢復預設值；必須額外使用 broker retained 訊息，否則每次重連都回到初始參數。
8. **安全性與擴充性**：明文 MQTT、無 TLS 與帳號認證；僅支援單一 broker；未處理 MQTT 重連退避、LWT 與訊息分段。
9. **硬體限制**：ESP32 僅支援 2.4 GHz Wi‑Fi，路由器（DIR‑612）需為 WPA2‑PSK、頻道 1–11、關閉無線隔離；序列埠須 `USB CDC On Boot = Enabled` 才能看到輸出。
10. **統計為累積量**：`gen`／`sent` 等計數重開機歸零，且 `sim/stats` 每 10 秒一筆，短時間故障率估計變異較大（樣本需 ≥2000 筆才穩定）。

### 6.3 生成過程觀察

- 首次 LLM 回應即可產出可編譯的主體程式（約 200 行），但整份系統從可編譯到「七種故障皆可偵測」共經過約 20 個人工介入回合。
- 其中約 10 個屬於**硬體與工具環境**（序號埠被佔用、2.4 GHz SSID 掃描、`nmcli` 介面名稱、broker IP 混淆、`tee` 區塊緩衝、draw.io 匯入格式），與 LLM 輸出品質無直接關係。
- 另約 10 個屬於**設計與實作缺陷**（靜默損毀未偵測、損毀被計為遺失、卡死比例、斷網頻率、重開機設定遺失、`KeyError`、損毀重複計數等），均是在**執行階段**由 log 或崩潰訊息才發現，而非在設計階段攔截。
- 本報告所載為迭代後的最終版本；純 LLM 生成的設計知識（為何如此設計、參數為何是這些數值）僅留存於對話紀錄中，未形成可驗證的模型或文件。
