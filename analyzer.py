# analyzer.py — 自動分類收到的資料（pip install paho-mqtt>=2.0）
import json, time, re, traceback, zlib
import paho.mqtt.client as mqtt
from collections import defaultdict

BROKER = "192.168.1.102"
STUCK_N = 5
KNOWN = {f"dev-{i:02d}" for i in range(5)}

state = {}  # 每台設備: max_seq, seen, missing(seq->發現時間), last_vals
#counts = {k: 0 for k in ["ok","corrupt","dup","reorder","gap","sensor_fail","stuck","offline_buffered"]}
counts = defaultdict(int) 
for k in ["ok","corrupt","dup","reorder","gap","sensor_fail",
          "stuck","stuck_detected","offline_buffered"]:
    counts[k] = 0 

def dev_state(dev_id):
    return state.setdefault(dev_id, {"max_seq": -1, "seen": set(), "missing": {}, "last_vals": None})

def handle_message(client, userdata, msg):
    # ===== 1) stats 先處理（不帶 CRC）=====
    if msg.topic == "sim/stats":
        s = json.loads(msg.payload)
        expected = s["gen"] - s["dropped"] + s["dup"] - s["qFull"]
        print(f"[STATS] {s} | expected_sent≈{expected} diff={s['sent']-expected}")
        return

    parts = msg.topic.split("/")               # sim/devices/<id>/telemetry
    if len(parts) < 4 or parts[2] not in KNOWN:
        return
    topic_id = parts[2]

    # ===== 2) CRC 驗證 =====
    raw = msg.payload.decode("utf-8", "replace")
    body, sep, crc_hex = raw.rpartition("*")
    try:
        ok_crc = bool(sep) and zlib.crc32(body.encode("utf-8")) == int(crc_hex, 16)
    except ValueError:
        ok_crc = False

    if not ok_crc:
        counts["corrupt"] += 1
        m_seq = re.search(r'"seq"\s*:\s*(\d+)', raw)
        if m_seq:                              # 救回序號：算「收到但損毀」，不算遺失
            s = dev_state(topic_id); q = int(m_seq.group(1))
            s["missing"].pop(q, None)
            if q > s["max_seq"]:
                if s["max_seq"] >= 0:
                    for m in range(s["max_seq"] + 1, q):
                        s["missing"][m] = time.time()
                s["max_seq"] = q
            s["seen"].add(q)
        print(f"[CORRUPT/CRC] {topic_id}: {raw[:60]!r}")
        return

    # ===== 3) CRC 正確才解析 =====
    d = json.loads(body)
    if d.get("id") != topic_id:
        counts["corrupt"] += 1
        print(f"[CORRUPT/ID] topic={topic_id} payload_id={d.get('id')}")
        return
    dev_id, seq = topic_id, int(d["seq"])

    # ===== 4) 序號分析 =====
    st = dev_state(dev_id)
    tags = []
    if seq in st["seen"]:
        tags.append("dup"); counts["dup"] += 1
    elif seq < st["max_seq"]:
        tags.append("reorder"); counts["reorder"] += 1
        st["missing"].pop(seq, None)
    elif seq > st["max_seq"] + 1 and st["max_seq"] >= 0:
        for m in range(st["max_seq"] + 1, seq):
            st["missing"][m] = time.time()
        tags.append(f"gap({seq-st['max_seq']-1})"); counts["gap"] += 1
    st["seen"].add(seq)
    st["max_seq"] = max(st["max_seq"], seq)

    # ===== 5) 感測器分析 =====
    t = d.get("temp")
    is_fail = t is None or not (-10 <= t <= 50)
    if is_fail:
        tags.append("sensor_fail"); counts["sensor_fail"] += 1

    st.setdefault("same", 0)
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
    else:
        print(f"[{dev_id}] seq={seq} {','.join(tags)}")

def on_message(client, userdata, msg):
    try:
        handle_message(client, userdata, msg)
    except Exception:
        print(f"[ANALYZER ERROR] topic={msg.topic} payload={msg.payload[:60]!r}")
        traceback.print_exc()  

def report():
    now = time.time()
    lost = {k: sum(1 for t in v["missing"].values() if now - t > 5) for k, v in state.items()}
    #print(f"\n=== SUMMARY {counts} | confirmed_lost(>5s)={lost} ===\n")
    print(f"\n=== SUMMARY {dict(counts)} | confirmed_lost(>5s)={lost} ===\n")

client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
client.on_message = on_message
client.connect(BROKER, 1883)
client.subscribe("sim/#")
client.loop_start()
try:
    while True:
        time.sleep(10); report()
except KeyboardInterrupt:
    client.loop_stop()
