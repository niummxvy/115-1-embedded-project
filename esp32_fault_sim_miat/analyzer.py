# analyzer.py — G6 驗證分析（含結果記錄）  pip install paho-mqtt>=2.0
import json, time, re, zlib, traceback, os, sys, csv, datetime
from collections import defaultdict
import paho.mqtt.client as mqtt

BROKER = "localhost"; STUCK_N = 5          # analyzer 和 mosquitto 不在同一台電腦時，改成 "192.168.1.102"
KNOWN = {f"dev-{i:02d}" for i in range(5)}

# ===================== 記錄設定（A65 報告輸出） =====================
RUN_ID  = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
LOG_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs")
os.makedirs(LOG_DIR, exist_ok=True)
CONSOLE_PATH = os.path.join(LOG_DIR, f"console_{RUN_ID}.log")
EVENT_PATH   = os.path.join(LOG_DIR, f"events_{RUN_ID}.jsonl")
SUMMARY_PATH = os.path.join(LOG_DIR, f"summary_{RUN_ID}.csv")

class Tee:                                  # 畫面輸出同時寫進檔案（stdout + stderr）
    def __init__(self, stream, f): self.stream, self.f = stream, f
    def write(self, s):
        self.stream.write(s); self.stream.flush()
        self.f.write(s); self.f.flush()
    def flush(self): self.stream.flush(); self.f.flush()

CONSOLE_F = open(CONSOLE_PATH, "a", encoding="utf-8", buffering=1)
sys.stdout = Tee(sys.__stdout__, CONSOLE_F)
sys.stderr = Tee(sys.__stderr__, CONSOLE_F)

EVENT_F   = open(EVENT_PATH, "a", encoding="utf-8", buffering=1)
SUMMARY_F = open(SUMMARY_PATH, "a", encoding="utf-8", newline="", buffering=1)
SUMMARY_W = csv.writer(SUMMARY_F)
COUNT_COLS = ["ok","corrupt","dup","reorder","gap","sensor_fail",
              "stuck","stuck_detected","offline_buffered"]
STATS_COLS = ["gen","sent","dropped","dup","corrupt","sensorFail","outages","qFull","heap"]
SUMMARY_W.writerow(["time","kind"] + COUNT_COLS + ["lost_total"]
                   + [f"esp_{c}" for c in STATS_COLS] + ["expected_sent","diff"])
SUMMARY_F.flush()
last_stats = {}

def log_event(kind, **kw):
    kw.update(t=round(time.time(), 3), kind=kind)
    EVENT_F.write(json.dumps(kw, ensure_ascii=False) + "\n"); EVENT_F.flush()

print(f"[LOG] console = {CONSOLE_PATH}")
print(f"[LOG] events  = {EVENT_PATH}")
print(f"[LOG] summary = {SUMMARY_PATH}")

# ===================== 狀態 =====================
state = {}
counts = defaultdict(int)
for k in COUNT_COLS:
    counts[k] = 0

def dev_state(dev_id):
    return state.setdefault(dev_id, {"max_seq": -1, "seen": set(), "missing": {},
                                     "last_vals": None, "same": 0, "last_corrupt": None})

# ===================== G6 =====================
def handle_message(client, userdata, msg):
    if msg.topic == "sim/stats":                              # R60 → X61
        s = json.loads(msg.payload)
        expected = s["gen"] - s["dropped"] + s["dup"] - s["qFull"]
        print(f"[STATS] {s} | expected_sent≈{expected} diff={s['sent']-expected}")
        last_stats.clear(); last_stats.update(s, expected=expected, diff=s["sent"] - expected)
        log_event("stats", **last_stats)
        return                                                # R6D → X60

    parts = msg.topic.split("/")                              # R61
    if len(parts) < 4 or parts[2] not in KNOWN: return
    topic_id = parts[2]

    raw = msg.payload.decode("utf-8", "replace")              # X62：CRC 驗證
    body, sep, crc_hex = raw.rpartition("*")
    try:
        ok_crc = bool(sep) and zlib.crc32(body.encode("utf-8")) == int(crc_hex, 16)
    except ValueError:
        ok_crc = False

    if not ok_crc:                                            # R62 → X63
        counts["corrupt"] += 1
        st = dev_state(topic_id)
        if raw == st["last_corrupt"]:
            counts["dup"] += 1
            print(f"[CORRUPT/CRC] {topic_id}: (duplicate of previous corrupt packet)")
            log_event("corrupt_crc_dup", dev=topic_id, raw=raw[:120])
            return
        st["last_corrupt"] = raw
        m_seq = re.search(r'"seq"\s*:\s*(\d+)', raw)          # 救回序號
        q = None
        if m_seq:
            q = int(m_seq.group(1))
            st["missing"].pop(q, None)
            if q > st["max_seq"]:
                if st["max_seq"] >= 0:
                    for m in range(st["max_seq"] + 1, q):
                        st["missing"][m] = time.time()
                st["max_seq"] = q
            st["seen"].add(q)
        print(f"[CORRUPT/CRC] {topic_id}: {raw[:60]!r}")
        log_event("corrupt_crc", dev=topic_id, seq=q, raw=raw[:120])
        return                                                # R6E → X60

    d = json.loads(body)                                      # R63 → X64：ID 一致性
    if d.get("id") != topic_id:                               # R64 → X63（Convergence OR）
        counts["corrupt"] += 1
        print(f"[CORRUPT/ID] topic={topic_id} payload_id={d.get('id')}")
        log_event("corrupt_id", dev=topic_id, payload_id=d.get("id"))
        return
    dev_id, seq = topic_id, int(d["seq"])                    # R65 → X65

    st = dev_state(dev_id); tags = []                         # X65–X68：序號分析
    if seq in st["seen"]:                                     # R66 → X66
        tags.append("dup"); counts["dup"] += 1
    elif seq < st["max_seq"]:                                 # R67 → X67
        tags.append("reorder"); counts["reorder"] += 1
        st["missing"].pop(seq, None)
    elif seq > st["max_seq"] + 1 and st["max_seq"] >= 0:      # R68 → X68
        for m in range(st["max_seq"] + 1, seq):
            st["missing"][m] = time.time()
        tags.append(f"gap({seq-st['max_seq']-1})"); counts["gap"] += 1
    st["seen"].add(seq); st["max_seq"] = max(st["max_seq"], seq)

    t = d.get("temp")                                         # X69（R69 / R6A-R6C）
    is_fail = t is None or not (-10 <= t <= 50)
    if is_fail:
        tags.append("sensor_fail"); counts["sensor_fail"] += 1
    if not is_fail:
        vals = (t, d.get("hum"))
        st["same"] = st["same"] + 1 if vals == st["last_vals"] else 0
        st["last_vals"] = vals
    if st["same"] >= STUCK_N:
        tags.append("stuck_detected"); counts["stuck_detected"] += 1
    if d.get("stuck"):
        tags.append("stuck"); counts["stuck"] += 1
    if d.get("rssi") == 0:
        tags.append("offline_buffered"); counts["offline_buffered"] += 1

    if not tags:
        counts["ok"] += 1
        log_event("ok", dev=dev_id, seq=seq, temp=t, hum=d.get("hum"), rssi=d.get("rssi"))
    else:
        print(f"[{dev_id}] seq={seq} {','.join(tags)}")       # R6F → X60
        log_event("tagged", dev=dev_id, seq=seq, tags=tags,
                  temp=t, hum=d.get("hum"), rssi=d.get("rssi"), stuck=d.get("stuck"))

def on_message(client, userdata, msg):
    try: handle_message(client, userdata, msg)
    except Exception:
        print(f"[ANALYZER ERROR] topic={msg.topic} payload={msg.payload[:60]!r}")
        traceback.print_exc()
        log_event("analyzer_error", topic=msg.topic, payload=msg.payload[:120].decode("utf-8", "replace"),
                  error=traceback.format_exc(limit=1))

def on_connect(client, userdata, flags, rc, properties=None):
    print(f"[MQTT] connected to {BROKER} rc={rc}")
    client.subscribe("sim/#")                                 # 斷線重連後也會重新訂閱

def report(kind="periodic"):                                  # X6x 報告（平行分支）
    now = time.time()
    lost = {k: sum(1 for t in v["missing"].values() if now - t > 5) for k, v in state.items()}
    print(f"\n=== SUMMARY {dict(counts)} | confirmed_lost(>5s)={lost} ===\n")
    SUMMARY_W.writerow([datetime.datetime.now().isoformat(timespec="seconds"), kind]
                       + [counts[c] for c in COUNT_COLS] + [sum(lost.values())]
                       + [last_stats.get(c, "") for c in STATS_COLS]
                       + [last_stats.get("expected", ""), last_stats.get("diff", "")])
    SUMMARY_F.flush()
    log_event("summary", report=kind, counts=dict(counts), lost=lost)

# ===================== 主程式 =====================
client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
client.on_connect = on_connect
client.on_message = on_message
print(f"[MQTT] connecting to {BROKER}:1883 ...")
client.connect(BROKER, 1883); client.loop_start()
try:
    while True: time.sleep(10); report()
except KeyboardInterrupt:
    pass
finally:
    client.loop_stop()
    report("final")                                           # Ctrl+C 時寫入最後一筆摘要
    print(f"[LOG] saved: {CONSOLE_PATH}\n[LOG] saved: {EVENT_PATH}\n[LOG] saved: {SUMMARY_PATH}")
    EVENT_F.close(); SUMMARY_F.close()
    sys.stdout, sys.stderr = sys.__stdout__, sys.__stderr__
    CONSOLE_F.close()