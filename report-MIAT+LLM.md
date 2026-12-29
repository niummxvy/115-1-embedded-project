# 報告二：MIAT 方法論＋LLM 協作

**題目：** 基於 ESP32 的多設備 IoT 數據與網路故障模擬器
**方法組別：** V‑B MIAT 系統設計方法論＋LLM 協作
**方法論依據：** 陳慶瀚，〈MIAT 系統設計與硬體高階合成方法論〉，義守大學電機工程學系
**平台：** ESP32‑S3（Arduino core 2.0.14）／D‑Link DIR‑612／Ubuntu 22.04／Mosquitto／Python 3.10

> MIAT 三階段：**(1) IDEF0 階層式、模組化功能架構 → (2) 每個功能模組以 GRAFCET 建立離散事件行為模型 → (3) 依合成規則把 GRAFCET 轉譯為控制器程式**。原論文第三階段目標為 VHDL 硬體合成；本專案實作平台為 ESP32 韌體，因此把合成規則改為 C++，其餘流程與模型工具（IDEF0、GRAFCET）皆依方法論執行。LLM 在本流程中負責：模型與綱要文件撰寫、GRAFCET 轉譯為程式、`.drawio` 圖形轉檔程式、以及驗證腳本。

---

## 1. 需求規格

### 1.1 功能需求（FR）

| 編號 | 功能需求 | 優先 |
|---|---|---|
| FR‑01 | 以單一 ESP32 模擬 5 台虛擬設備，各有獨立 `id`、取樣週期（1000–5000 ms） | 高 |
| FR‑02 | 產生隨機遊走的 `temp`（−10–50 °C）、`hum`（0–100 %RH） | 高 |
| FR‑03 | 封包欄位：`id`、`seq`、`ts`、`temp`、`hum`、`stuck`、`rssi`，並附加 CRC32 | 高 |
| FR‑04 | 注入丟包（`dropRate`） | 高 |
| FR‑05 | 注入重複（`dupRate`） | 高 |
| FR‑06 | 注入隨機延遲造成亂序（`maxDelayMs`） | 高 |
| FR‑07 | 注入封包損毀：位元翻轉或截斷（`corruptRate`） | 高 |
| FR‑08 | 注入感測器異常值：−999／`null`／1e6（`sensorFailRate`） | 中 |
| FR‑09 | 注入感測器卡死（`stuckEnter`／`stuckExit`） | 中 |
| FR‑10 | 注入 Wi‑Fi／MQTT 斷網（`outageRate`、`outageMs`、`forceOutage`） | 高 |
| FR‑11 | 透過 `sim/control` 於執行中更新故障參數，支援 retained 訊息 | 高 |
| FR‑12 | 每 10 秒發佈 `sim/stats` 統計資訊 | 高 |
| FR‑13 | Python 分析程式自動分類七種故障並輸出 `SUMMARY` | 高 |
| FR‑14 | 統計交叉比對公式：`expected_sent = gen − dropped + dup − qFull` | 中 |
| FR‑15 | 斷網期間封包保留於佇列，連線後補送（離線緩衝） | 中 |

### 1.2 品質需求（NFR）

| 編號 | 品質需求 | 驗收方式 |
|---|---|---|
| NFR‑01 | **可追溯性**：每個功能模組須對應一個 IDEF0 活動與一個 GRAFCET | 第 5.4 節追溯表 |
| NFR‑02 | **平台限制**：ESP32‑S3、4 MB flash、240 MHz、僅支援 2.4 GHz Wi‑Fi（DIR‑612） | Tools 設定、A1 機制 |
| NFR‑03 | **即時性**：`loop()` 週期 ≤ 10 ms，控制指令 1 秒內生效 | `delay(5)`、G5 |
| NFR‑04 | **記憶體**：heap 穩定，無洩漏 | `sim/stats` 的 `heap` 欄位 |
| NFR‑05 | **可維護性**：新增一種故障類型時，可由模型直接指出所有修改位置 | 第 5.4 節追溯表 |
| NFR‑06 | **可測試性**：每種故障皆可由 log 與 stats 交叉驗證 | 第 5 節驗證紀錄 |
| NFR‑07 | **通訊可靠性**：單一位元錯誤必可偵測；遺失封包 5 秒後確認 | CRC32、分析器 `confirmed_lost(>5s)` |
| NFR‑08 | **重用性**：模型可作為其他專案模板 | 模型檔案可獨立交付 |

---

## 2. 系統設計（IDEF0）

本階段採 IDEF0：功能方塊以**動詞**命名，箭頭以**名詞**命名並分成 Input（左入）／Control（上入）／Output（右出）／Mechanism（下入）四類（ICOM）。系統由 A‑0 情境圖往下分解為 A0，再分解為 A1–A6；A1–A6 各有第二層分解（A11–A13、A21–A23、A31–A34、A41–A44、A51–A54、A61–A65）。

### 2.1 A‑0 情境圖

```
                    ［Controls］故障參數(FaultCfg)、Wi-Fi/MQTT 設定、統計週期
                                  ↓           ↓                    ↓
虛擬設備參數 →┌──────────────────────────────┐→ 遙測封包(sim/devices/+/telemetry)
控制訊息      →│ 模擬並分析多設備 IoT 故障 A0 │→ 統計資訊(sim/stats)
(sim/control)→└──────────────────────────────┘→ 故障分析結果
                                  ↑           ↑                    ↑
                    ［Mechanisms］ESP32-S3、DIR-612、Mosquitto、Ubuntu+Python
```

### 2.2 A0 第一層分解（A1–A6）與 ICOM 表

| 模組 | 動詞性名稱 | Input（左） | Control（上） | Output（右） | Mechanism（下） |
|---|---|---|---|---|---|
| A1 | 產生感測數據 | 虛擬設備參數 | 取樣週期；故障參數(`stuckEnter/stuckExit`) | 原始感測值 | ESP32‑S3（`esp_random`） |
| A2 | 注入資料故障 | 原始感測值 | 故障參數(`sensorFailRate`,`corruptRate`) | 帶 CRC 的封包 | ArduinoJson、CRC32 |
| A3 | 排程延遲發送 | 帶 CRC 的封包 | 故障參數(`dropRate`,`dupRate`,`maxDelayMs`)；連線狀態 | 遙測封包 | 延遲佇列(24)、PubSubClient |
| A4 | 管理網路連線 | 斷網觸發(`forceOutage`) | Wi‑Fi/MQTT 設定；故障參數(`outageRate`,`outageMs`) | 連線狀態 | ESP32 Wi‑Fi、DIR‑612 |
| A5 | 處理控制與統計 | 控制訊息、統計計數 | 統計週期(10 s) | 故障參數；統計資訊；斷網觸發 | PubSubClient、retained 訊息 |
| A6 | 分析故障 | 遙測封包、統計資訊 | CRC 規則、判斷門檻（`STUCK_N=5`、遺失確認 5 s） | 故障分析結果 | Mosquitto、Python paho‑mqtt |

**主要內部箭頭（A0 頁面）**

| 箭頭 | 類型 | 由 → 到 |
|---|---|---|
| 原始感測值 | Input | A1 → A2 |
| 帶 CRC 的封包 | Input | A2 → A3 |
| 遙測封包 | Input | A3 → A6 |
| 連線狀態 | Control | A4 → A3 |
| 斷網觸發 | Input | A5 → A4 |
| 故障參數 | Control | A5 → A1、A2、A3、A4 |
| 統計資訊 | Input | A5 → A6（外部再由 A6 輸出） |
| 統計計數 | Input（回饋，虛線） | A1–A4 → A5 |

### 2.3 第二層分解摘要

| 父模組 | 子活動 | 子活動名稱 |
|---|---|---|
| A1 | A11、A12、A13 | 排程取樣時機；更新感測器狀態；產生感測值 |
| A2 | A21、A22、A23 | 注入感測器異常；序列化並計算 CRC；注入封包損毀 |
| A3 | A31、A32、A33、A34 | 判斷丟包；排入延遲佇列；注入重複；發佈到期封包 |
| A4 | A41、A42、A43、A44 | 連線 Wi‑Fi；連線 MQTT；觸發斷網；計時恢復連線 |
| A5 | A51、A52、A53、A54 | 接收控制訊息；更新故障參數；累計統計計數；發佈統計資訊 |
| A6 | A61、A62、A63、A64、A65 | 驗證 CRC；驗證設備 ID；分析序號；分析感測值；彙整統計 |


**規模統計**：8 頁圖（A‑0、A0、A1–A6）、30 個功能方塊（A0 + 6 模組 + 23 子功能）、1 份綱要。


---

## 3. 行為建模（GRAFCET）

### 3.1 建模方式與五種建構單元

每個 IDEF0 模組視為獨立離散事件系統，以 GRAFCET 的**步驟（方塊）**、**轉移條件（橫槓，$R_i\in\{0,1\}$）**與**有向連結**建立模型；步驟 Xi 對應致動方塊 Ai。MIAT 的五種建構單元在本模型的使用情形如下：

| 建構單元 | 語意 | 本模型使用位置 |
|---|---|---|
| Primitive | 單步 → 單轉移 → 單步 | 大多數轉移，如 G1 的 R12（X11→X12） |
| Divergence AND | 一轉移同時啟動多步（平行） | G0 的 R0：同時啟動 X1–X4（G1–G5 並行） |
| Convergence AND | 多步到齊才轉移 | **本模型未使用**（目前無需同步兩條分支，見 6.2） |
| Divergence OR | 一步後多個轉移條件擇一 | G2 的 R21/R22、G6 的 R62/R63 |
| Convergence OR | 多轉移皆可進入同一點 | G6 的 R62 與 R64 都進入 X63（CRC 失敗或 ID 不一致） |

### 3.2 各 GRAFCET 與模組對照

| GRAFCET | 對應 IDEF0 | 名稱 | 步驟數 | 轉移數 |
|---|---|---|---|---|
| G0 | A0 | 系統主控 | 5 | 1 |
| G1 | A4 | 管理網路連線 | 4 | 7 |
| G2 | A1+A2+A3 | 設備排程與故障注入（5 個實例） | 9 | 12 |
| G3 | A1 | 感測器卡死狀態（5 個實例） | 2 | 2 |
| G4 | A3 | 延遲佇列發送 | 2 | 2 |
| G5 | A5 | 控制與統計（兩條並行子流程） | 4 | 4 |
| G6 | A6 | 故障分析 | 10 | 16 |
| 合計 | | | **36** | **44** |



---

## 4. 合成與實作（逐模組 GRAFCET → C++）

### 4.1 合成規則（依論文圖 7 的五種建構單元，改為 C++）

| 建構單元 | 合成規則（C++） | 本專案使用位置 |
|---|---|---|
| Primitive | `if (Xi && Ri) { Xi = 0; Xj = 1; }` | G1 R12、G4 R40、G5 R50 |
| Divergence AND | `if (X0 && R0) { X0 = 0; X1 = X2 = X3 = X4 = 1; }` | G0 R0（啟動四條分支） |
| Convergence AND | `if (X0 && X1 && R0) { X0 = 0; X1 = 0; Xn = 1; }` | 本模型未使用 |
| Divergence OR | `if (X0 && R0) { X0 = 0; X1 = 1; } else if (X0 && R1) { X0 = 0; Xn = 1; }` | G2 R21/R22、G6 R62/R63 |
| Convergence OR | `if (X0 && R0) { X0 = 0; Xn = 1; } else if (X1 && R1) { X1 = 0; Xn = 1; }` | G6 R62 與 R64 都進入 X63 |

致動方塊對應：`Ai <= Xi`，即若 `Xi` 為真則執行動作；同一輪 `loop()` 依 X1→X4 的順序呼叫各模組，即 Divergence AND 的協作式並行。

### 4.2 模組對照表

| GRAFCET / 步驟 | C++ 函式 | 函式內對應註解 |
|---|---|---|
| G0 X0 | `setup()` | 初始化虛擬設備與 Wi‑Fi |
| G0 X1–X4 | `loop()` | 依序呼叫 `G1_network()`、`G2_G3_devices()`、`G4_queue()`、`G5_stats()` |
| G1 X10–X13 | `G1_network()` | R10–R16 逐條對應 `if / else if` |
| G2 X20–X28、G3 X30–X31 | `G2_G3_devices()` | 每台設備一個實例，R20–R2C、R30–R31 |
| G4 X40–X41 | `G4_queue()` | R40（到期且已連線）→ X41 |
| G5 X50–X51 | `G5_stats()` | R50（連線且 10 s）→ X51 |
| G5 X52–X53 | `onMessage()` | R52（收到 `sim/control`）→ X53 |
| G6 X60–X69 | `analyzer.handle_message()` | X61 stats、X62 CRC、X64 ID、X65 序號、X69 感測值 |



---

## 5. 驗證與實測

### 5.1 序列監視器（115200，USB CDC On Boot = Enabled）

```text
[BOOT] started
[NET] MQTT connecting to 192.168.1.102:1883 ...
[NET] MQTT connected
[CTRL] fault config updated
[FAULT] network outage 5000 ms
[FAULT] outage ended, reconnecting
[NET] MQTT connected
```

**解讀**：`[NET] MQTT connected` 對應 G1 的 R12（X11→X12）；`[FAULT] network outage` 對應 R14（X12→X13），由 `outageRate` 或 `forceOutage` 觸發；`[FAULT] outage ended` 對應 R16（X13→X10）；`[CTRL] fault config updated` 對應 G5 的 R52（X52→X53）。

### 5.2 `mosquitto_sub` 輸出與分類

```text
# 正常（rssi 為負值，尾端帶 CRC32）
sim/devices/dev-00/telemetry {"id":"dev-00","seq":834,"ts":1288110,"temp":20.85,"hum":47.14,"stuck":false,"rssi":-26}*A3F21C09

# 封包損毀（截斷 → CRC 驗證失敗）
sim/devices/dev-00/telemetry {"id":"dev-00","seq":771,"ts":883386,"temp":19.97,"hum":37.0
[CORRUPT/CRC] dev-00 seq=771

# 位元翻轉造成欄位名稱錯誤
[CORRUPT/CRC] dev-01: '{"id":"dev-01","seq&:37,"ts":107023,"temp":26.77,"hum":37.19'

# 亂序：seq=791 先到（gap(1)），790 晚到（reorder）
[dev-00] seq=791 gap(1),stuck_detected,stuck,offline_buffered
[dev-00] seq=790 reorder,stuck_detected,stuck

# 重複
[dev-02] seq=233 dup,stuck_detected,stuck

# 感測器異常
[dev-03] seq=292 sensor_fail,stuck_detected,stuck

# 斷網離線緩衝
[dev-04] seq=450 offline_buffered
[dev-01] seq=408 offline_buffered
```

### 5.3 `sim/stats` 交叉比對

```text
sim/stats {"gen":2076,"sent":2024,"dropped":86,"dup":35,"corrupt":66,"sensorFail":16,"outages":44,"qFull":0,"heap":275636}
[STATS] ... | expected_sent≈2025 diff=-1
```

核對：$\text{expected\_sent} = \text{gen} - \text{dropped} + \text{dup} - \text{qFull} = 2076 - 86 + 35 - 0 = 2025$，與 `sent = 2024` 差 $1$，對應佇列中尚未到期的 1 筆。

| 欄位 | 值 | 解讀 |
|---|---|---|
| `gen` | 2076 | 產生封包總數（G2 X25） |
| `sent` | 2024 | 成功發佈（G4 X41） |
| `dropped` | 86 | $86/2076 \approx 4.1\%$（設定 5%，G2 R27） |
| `dup` | 35 | $35/2076 \approx 1.7\%$（設定 2%，G2 R29） |
| `corrupt` | 66 | $66/2076 \approx 3.2\%$（設定 3%，G2 R24） |
| `sensorFail` | 16 | $16/2076 \approx 0.77\%$（設定 1%，G2 R21） |
| `outages` | 44 | 斷網次數（G1 R14） |
| `qFull` | 0 | 佇列未滿（G2/X27 無丟棄） |
| `heap` | 275636 | 記憶體穩定，無洩漏（NFR‑05） |

### 5.4 模型追溯表（FR/NFR → IDEF0 → GRAFCET → 程式）

| 需求 | IDEF0 | GRAFCET | 程式對照 |
|---|---|---|---|
| FR‑01 5 台設備 | A1 | G2 instances | `devs[NUM_DEVICES]` |
| FR‑02 隨機遊走 | A13 | G2 X21 | `G2_G3_devices()` |
| FR‑03 封包欄位＋CRC | A13、A22 | G2 X23 | `serializePayload()` |
| FR‑04 丟包 | A31 | G2 R27/X26 | `chance(fault.dropRate)` |
| FR‑05 重複 | A33 | G2 R29/X28 | `chance(fault.dupRate)` |
| FR‑06 延遲/亂序 | A32 | G2 X27、G4 R40 | `enqueue()`／`G4_queue()` |
| FR‑07 損毀 | A23 | G2 R24/X24 | `injectCorrupt()` |
| FR‑08 異常值 | A21 | G2 R21/X22 | `serializePayload()` 內 sensorFail |
| FR‑09 卡死 | A12 | G3 R30/R31 | `G2_G3_devices()` 內 stuck 切換 |
| FR‑10 斷網 | A41–A44 | G1 R14/R16 | `G1_network()` |
| FR‑11 控制 | A51、A52 | G5 R52/X53 | `onMessage()` |
| FR‑12 統計 | A53、A54 | G5 R50/X51 | `G5_stats()` |
| FR‑13 分析 | A61–A65 | G6 X60–X69 | `handle_message()` |
| FR‑14 交叉比對 | A54、A65 | G6 R60/X61 | `[STATS]` 分支 |
| FR‑15 離線緩衝 | A32、A34 | G4 R40 | `G4_queue()` |
| NFR‑01 追溯性 | 全部 | 全部 | 本表 |
| NFR‑02 平台限制 | A1 mechanism | G1 X10/R10 | `WiFi.begin()`、2.4 GHz SSID |
| NFR‑03 即時性 | — | G0 R0 | `loop()` 中 `delay(5)` |
| NFR‑04 記憶體 | A53 mechanism | G5 X51 | `sim/stats` 的 `heap` |
| NFR‑05 可維護性 | A2/A3 | G2、G6 | 新增故障 → 修改表中 4 個位置 |
| NFR‑06 可測試性 | A6 | G6 | 七種標記均可由 log 驗證 |
| NFR‑07 通訊可靠性 | A22/A23 | G2 X23 | CRC32、`confirmed_lost(>5s)` |
| NFR‑08 重用性 | A‑0、A0 | G0 | 模型可獨立交付 |


### 5.6 模型圖形化
見下方附錄

---

## 6. 討論

### 6.1 本報告附帶的模型與工具交付物

| 檔案 | 內容 | 用途 |
|---|---|---|
| `miat.drawio` | 15 頁圖檔（8 頁 IDEF0、7 頁 GRAFCET） | 插入報告、手動微調版面 |
| `esp32_fault_sim_miat.ino` | 逐模組對應 GRAFCET 的韌體 | 第三階段合成成果 |
| `analyzer.py` | G6 對應的故障分析器 | 驗證與統計交叉比對 |


### 6.2 模型與實作的觀察

1. **模型的建構單元很快反映出程式的並行性**：G0 的 Divergence AND 直接對應 `loop()` 中依序呼叫 G1–G4 的協作式並行；若日後改為 FreeRTOS 多工，只需把每條分支換成一個 task，模型不需改。
2. **並行與互斥的規格化**：G5 有兩條並行子流程（X50–X51 統計、X52–X53 控制），兩者透過共享的 `FaultCfg` 互動；這個互動在模型中變成 A5→A4、A5→A1–A3 的控制箭頭，而不是散在程式各處的條件判斷。
3. **Convergence AND 在本模型未出現**：目前兩條或以上的分支不需要在特定點會合；若未來加入「同時等待佇列清空與統計週期到點才發佈」，即可用 Convergence AND 建構單元擴充。
5. **LLM 在 MIAT 流程中的角色**：IDEF0/GRAFCET 的撰寫、GRAFCET→C++ 轉譯、`.drawio` 轉檔程式與驗證腳本都由 LLM 加速完成；人負責領域判斷（例如是否要保留設定、卡死機率的語意）與實機環境除錯。換言之，MIAT 提供了**可檢查的中介表示**，LLM 才能把「規格 → 模型 → 程式」的轉譯自動化，而不只是憑經驗直接產出程式。

### 6.3 缺陷紀錄表（本專案工作階段）

| 編號 | 缺陷 | 本工作階段發現階段 | 若 MIAT 模型先行，可否在模型層攔截 | 模型依據 |
|---|---|---|---|---|
| D1 | 連線失敗時無 debug 輸出 | 執行階段（序列監視器空白） | 可 | G1 R13「連線失敗」與 R11 重試轉移已定義 |
| D2 | 靜默損毀無法偵測（`dev-00`→`dev-08` 假設備） | 執行階段（執行 3 小時後） | 可 | A22 算 CRC、A23 損毀、A61 驗 CRC |
| D3 | 損毀封包被計成遺失 | 執行階段（比對 `gap`） | 可 | G6 X63 救回序號，已分離「損毀」與「遺失」 |
| D4 | `counts["stuck_detected"]` KeyError 使執行緒中止 | 執行階段（paho 執行緒） | 不可（實作疏漏） | — |
| D5 | 重開機後斷網設定失效 | 執行階段（stats 交叉比對） | 可 | A5→A4 控制箭頭與 G5 X52「含 retained」 |
| D6 | `stuckRate` 同時控制進入與恢復 → 卡死 50% | 執行階段（統計觀察） | 可 | G3 R30/R31 兩條轉移機率相等 → 穩態比例可計算 |
| D7 | `outageRate=0.001` 在 5 ms loop → 約每 5 秒斷網 | 執行階段（頻繁 `rssi:0`） | 可 | G0 R0 迴圈週期與 G1 R14 可推算 |
| D8 | topic 與 payload 的 `id` 不一致未檢查 | 執行階段（假設備） | 可 | G6 X64 |
| D9 | 重複的損毀封包被計成 dup 同時又計 corrupt | 執行階段（統計不一致） | 不可（分析器實作細節） | — |
| 合計 | 9 項 | 全部在執行階段發現 | 5/9 具模型層可攔截性 | 設計缺陷比例 55.6% |

> 上述「模型層可攔截」為回溯判斷（模型部分是在除錯後才補齊），不是當時的實際攔截紀錄。

### 6.4 優點與限制

**優點**
- **可追溯性**：需求（FR/NFR）→ IDEF0 活動 → GRAFCET 步驟 → 程式函式，逐層對應（5.4 節）。
- **可維護性**：新增故障類型時，修改位置可由模型直接指出（A2 或 A3 的子活動、G2 的轉移、G6 的步驟）。

**限制**
- **工具鏈與學習成本**：需熟悉 IDEF0/GRAFCET、draw.io；另外要維護模型與程式兩份產出，若無自動化轉譯，兩者可能不同步（本專案以 LLM 撰寫轉譯與檢查腳本降低此成本）。
- **無法涵蓋硬體環境**：Wi‑Fi 2.4 GHz、SSID 掃描、序號埠佔用、broker IP 等問題與 MIAT 模型無關，仍須實機除錯。
- **模型精細度與成本取捨**：目前模型到「功能活動」與「GRAFCET 步驟」層級；若要合成真正的硬體電路（MIAT 原始目標的 VHDL），還需補上時序、資料路徑與組合邏輯的建模，這超出本專案韌體實作的需求。
- **LLM 生成的模型需人工核對**：`.drawio` 自動版面、語意檢查的實際輸出仍需執行並替換報告中的預期結果，不可直接引用預期值。

### 6.5 結論

本專案以 MIAT 方法論完成「功能架構（IDEF0 A‑0 → A0 → A1–A6）→ 行為模型（GRAFCET G0–G6，36 步驟／44 轉移）→ 逐模組合成（GRAFCET → C++）」三階段流程；程式部分以 `esp32_fault_sim_miat.ino` 與 `analyzer.py` 實作並以 log／stats 交叉比對驗證。與純 LLM 生成相比，本方法以可控的模型撰寫成本，換得明確的追溯性、可驗證的模型、以及 7 種故障在 log 與統計上的一致對應，適合作為後續系統（含硬體合成）的設計基礎。


## 7. 附錄