# xml2drawio.py — 把 idef0.xml + grafcet.xml 轉成 draw.io 檔（每張圖一頁）
# 用法: python3 xml2drawio.py idef0.xml grafcet.xml miat.drawio
# 注意：版面是自動排列的，回邊（loop back）的連線可能交錯，請在 draw.io 裡手動微調；我沒有實測過
import sys, html, itertools, xml.etree.ElementTree as ET

uid = itertools.count(2)
esc = lambda s: html.escape(s or "")

def page(mxfile, name):
    d = ET.SubElement(mxfile, "diagram", name=name, id=f"p{next(uid)}")
    m = ET.SubElement(d, "mxGraphModel", dx="1200", dy="800", grid="1", gridSize="10",
                      page="1", pageWidth="1654", pageHeight="1169")
    r = ET.SubElement(m, "root")
    ET.SubElement(r, "mxCell", id="0")
    ET.SubElement(r, "mxCell", id="1", parent="0")
    return r

def vertex(r, label, x, y, w, h, style):
    i = f"c{next(uid)}"
    c = ET.SubElement(r, "mxCell", id=i, value=label, style=style, vertex="1", parent="1")
    ET.SubElement(c, "mxGeometry", {"x": str(x), "y": str(y), "width": str(w), "height": str(h), "as": "geometry"})
    return i

def edge(r, label, style, src=None, tgt=None, sp=None, tp=None):
    a = {"id": f"c{next(uid)}", "value": label, "style": style, "edge": "1", "parent": "1"}
    if src: a["source"] = src
    if tgt: a["target"] = tgt
    c = ET.SubElement(r, "mxCell", a)
    g = ET.SubElement(c, "mxGeometry", {"relative": "1", "as": "geometry"})
    if sp: ET.SubElement(g, "mxPoint", {"x": str(sp[0]), "y": str(sp[1]), "as": "sourcePoint"})
    if tp: ET.SubElement(g, "mxPoint", {"x": str(tp[0]), "y": str(tp[1]), "as": "targetPoint"})

TITLE = "text;html=1;fontSize=16;fontStyle=1;align=left;"

# ======================= IDEF0 =======================
BOX   = "rounded=0;whiteSpace=wrap;html=1;fontStyle=1;"
ARROW = "edgeStyle=orthogonalEdgeStyle;rounded=0;html=1;endArrow=block;endFill=1;fontSize=10;"

def idef0_pages(mxfile, path):
    for dg in ET.parse(path).getroot().iter("diagram"):
        r = page(mxfile, f"IDEF0 {dg.get('id')}")
        vertex(r, esc(f"IDEF0 {dg.get('id')}：{dg.get('title')}"), 40, 10, 600, 30, TITLE)
        acts = list(dg.iter("activity"))
        arrows = list(dg.iter("arrow"))
        geo, ids = {}, {}
        for i, a in enumerate(acts):
            x, y, w, h = (500, 300, 240, 110) if len(acts) == 1 else (120 + i*250, 120 + i*150, 170, 80)
            geo[a.get("id")] = (x, y, w, h)
            ids[a.get("id")] = vertex(r, esc(f"{a.get('name')}<br>{a.get('id')}").replace("&lt;br&gt;", "<br>"), x, y, w, h, BOX)

        # 內部箭頭（功能方塊之間）
        entry = {"input": "entryX=0;entryY=0.5;", "control": "entryX=0.5;entryY=0;",
                 "mechanism": "entryX=0.5;entryY=1;", "output": "entryX=0;entryY=0.5;"}
        for ar in arrows:
            for s in ar.get("from").split():
                for t in ar.get("to").split():
                    if s in ids and t in ids:
                        edge(r, esc(ar.get("name")), ARROW + "exitX=1;exitY=0.5;" + entry[ar.get("type")],
                             ids[s], ids[t])

        def covered(aid, name, outgoing):
            base = name.split("(")[0]
            for ar in arrows:
                ends = ar.get("from" if outgoing else "to").split()
                other = ar.get("to" if outgoing else "from").split()
                if aid in ends and any(o in ids for o in other) and \
                   (base.startswith(ar.get("name")) or ar.get("name").startswith(base)):
                    return True
            return False

        # 外部 ICOM 短箭頭（沒有被內部箭頭連到的才畫）
        for a in acts:
            aid = a.get("id"); x, y, w, h = geo[aid]
            for kind in ("input", "control", "mechanism", "output"):
                names = [e.text for e in a.findall(kind) if not covered(aid, e.text, kind == "output")]
                for k, n in enumerate(names):
                    f = round((k + 1) / (len(names) + 1), 2)
                    if kind == "input":
                        edge(r, esc(n), ARROW + f"entryX=0;entryY={f};", tgt=ids[aid], sp=(x - 150, y + h*f))
                    elif kind == "control":
                        edge(r, esc(n), ARROW + f"entryX={f};entryY=0;", tgt=ids[aid], sp=(x + w*f, y - 90))
                    elif kind == "mechanism":
                        edge(r, esc(n), ARROW + f"entryX={f};entryY=1;", tgt=ids[aid], sp=(x + w*f, y + h + 90))
                    else:
                        edge(r, esc(n), ARROW + f"exitX=1;exitY={f};", src=ids[aid], tp=(x + w + 170, y + h*f))

# ======================= GRAFCET =======================
STEP   = "whiteSpace=wrap;html=1;fontStyle=1;"
INIT   = "shape=ext;double=1;whiteSpace=wrap;html=1;fontStyle=1;"        # 初始步驟：雙方框
ACTION = "rounded=0;whiteSpace=wrap;html=1;align=left;spacingLeft=4;fontSize=10;"
BAR_R  = "html=1;fillColor=#000000;strokeColor=#000000;labelPosition=right;verticalLabelPosition=middle;align=left;verticalAlign=middle;fontSize=10;spacingLeft=6;"
BAR_L  = "html=1;fillColor=#000000;strokeColor=#000000;labelPosition=left;verticalLabelPosition=middle;align=right;verticalAlign=middle;fontSize=10;spacingRight=6;"
LINK   = "endArrow=none;html=1;rounded=0;"
FLOW   = "edgeStyle=orthogonalEdgeStyle;rounded=0;html=1;endArrow=classic;exitX=0.5;exitY=1;entryX=0.5;entryY=0;"

def grafcet_pages(mxfile, path):
    for g in ET.parse(path).getroot().iter("grafcet"):
        r = page(mxfile, f"GRAFCET {g.get('id')}")
        vertex(r, esc(f"GRAFCET {g.get('id')}：{g.get('name')}（模組 {g.get('module')}）"), 40, 10, 800, 30, TITLE)
        SX, step_id, step_y = 520, {}, {}
        for i, s in enumerate(g.iter("step")):
            y = 70 + i * 150
            sid = s.get("id"); step_y[sid] = y
            step_id[sid] = vertex(r, sid, SX, y, 50, 50, INIT if s.get("initial") == "true" else STEP)
            act = "<br>".join(esc(a.text) for a in s.findall("action"))
            a_id = vertex(r, act, SX + 90, y, 320, 50, ACTION)
            edge(r, "", LINK + "exitX=1;exitY=0.5;entryX=0;entryY=0.5;", step_id[sid], a_id)

        per_step = {}
        for t in g.iter("transition"):
            first = t.get("from").split()[0]
            j = per_step.get(first, 0); per_step[first] = j + 1
            bx = SX + 5 - j * 150                      # Divergence OR：分支往左排開
            by = step_y[first] + 50 + 40
            label = esc(f"{t.get('id')}: {t.get('condition')}")
            bar = vertex(r, label, bx, by, 40, 4, BAR_R if j == 0 else BAR_L)
            for s in t.get("from").split():
                edge(r, "", LINK + "exitX=0.5;exitY=1;entryX=0.5;entryY=0;", step_id[s], bar)
            for s in t.get("to").split():
                edge(r, "", FLOW, bar, step_id[s])

if __name__ == "__main__":
    idef0_xml, grafcet_xml, out = sys.argv[1:4]
    mxfile = ET.Element("mxfile", host="xml2drawio")
    idef0_pages(mxfile, idef0_xml)
    grafcet_pages(mxfile, grafcet_xml)
    ET.ElementTree(mxfile).write(out, encoding="utf-8")
    print(f"wrote {out}")
