#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ptcam 意圖操作：用一句話說想做什麼，本機 LLM（Ollama）把它轉成雲台操作並執行。

  python3 ptcam_agent.py --ip 192.168.50.74 "幫我盯著人，有人出現就通知我"
  python3 ptcam_agent.py --ip 192.168.50.74 "往左看一點，然後告訴我畫面裡有什麼"
  python3 ptcam_agent.py --ip 192.168.50.74 --dry "每 10 秒拍一張，拍 6 張"     # 只看模型的計畫，不執行

需要本機有 Ollama（http://localhost:11434）。文字模型負責把意圖轉成操作清單，看圖模型只在問「畫面裡有什麼」時才用。
模型只能從下面的操作表裡選，角度與秒數會再檢查範圍，所以它寫錯也不會讓雲台做出表以外的事。
"""
import argparse, base64, json, sys, time, urllib.request

OLLAMA = "http://localhost:11434"
TARGETS = {"人": 0, "任何物件": -1, "球": 32, "瓶子": 39, "杯子": 41, "貓": 15, "狗": 16, "泰迪熊": 77}

SYSTEM = """你是雲台攝影機的操作員。使用者用中文說出想做的事，你把它轉成操作清單，只輸出 JSON，不要其他文字。

輸出格式：{"actions":[{"do":"操作名稱", ...參數}], "say":"一句話告訴使用者你要做什麼"}

可用的操作（只能用這些）：
- {"do":"move","left":度數,"right":度數,"up":度數,"down":度數}　從目前方向再轉多少度，只寫需要的方向，度數都是正整數（「往左一點」＝left 15，「看右邊」＝right 30，「稍微抬頭」＝up 10，「低頭一點」＝down 10）。
- {"do":"aim","left":度數,"right":度數,"up":度數,"down":度數}　從正前方算起，轉到指定方向（「轉到左邊 45 度的位置」＝left 45）。左右最多 90，往上最多 45，往下最多 18。
- {"do":"home"}　回到正前方。
- {"do":"track","on":true或false,"target":"人|任何物件|球|瓶子|杯子|貓|狗|泰迪熊"}　開始或停止自動追蹤某種對象。
- {"do":"notify","on":true或false}　對象出現時通知使用者（開或關）。
- {"do":"record","sec":整數}　錄影幾秒（5～600）。
- {"do":"lapse","every":整數,"n":整數}　定時拍照：每隔幾秒拍一張（2～3600），共幾張（0＝拍到停止）。
- {"do":"stop"}　停止錄影與定時拍照。
- {"do":"look","question":"要問畫面的問題"}　拍一張現在的畫面，回答畫面裡有什麼。
- {"do":"status"}　回報雲台目前狀態。

規則：
- 一句話可能要好幾個操作，照順序列出。要先轉再看，就先 move 或 aim 再 look。
- 「盯著」「跟著」「看著某人」＝track。「有人來告訴我」＝track 開 ＋ notify 開。
- 使用者沒說的事不要做。聽不懂或做不到，actions 給空陣列，在 say 說明原因。
目前雲台狀態：%s"""


def http_json(url, body=None, timeout=120):
    req = urllib.request.Request(url, data=json.dumps(body).encode("utf-8") if body is not None else None, headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def cam(ip, path, timeout=20):
    return http_json("http://%s%s" % (ip, path), timeout=timeout)


def clamp(v, lo, hi, default=0):
    try:
        return max(lo, min(hi, int(v)))
    except (TypeError, ValueError):
        return default


def plan(model, text, state):
    r = http_json(OLLAMA + "/api/chat", {"model": model, "stream": False, "think": False, "format": "json", "options": {"temperature": 0, "num_ctx": 4096},
                                         "messages": [{"role": "system", "content": SYSTEM % state}, {"role": "user", "content": text}]})
    return json.loads(r["message"]["content"])


def describe(vmodel, ip, question):
    with urllib.request.urlopen("http://%s/jpg" % ip, timeout=10) as r:
        img = base64.b64encode(r.read()).decode("ascii")
    r = http_json(OLLAMA + "/api/chat", {"model": vmodel, "stream": False, "options": {"temperature": 0, "num_ctx": 4096},
                                         "messages": [{"role": "user", "content": "請用繁體中文、兩三句話回答：" + question, "images": [img]}]}, timeout=180)
    return r["message"]["content"].strip()


def run(ip, a, vmodel):
    do = a.get("do")
    if do in ("move", "aim"):               # 韌體的角度：左右正數＝往左，俯仰正數＝抬頭
        p = clamp(a.get("left"), 0, 180) - clamp(a.get("right"), 0, 180); t = clamp(a.get("up"), 0, 90) - clamp(a.get("down"), 0, 90)
        q = "dpan=%d&dtilt=%d" % (p, t) if do == "move" else "pan=%d&tilt=%d" % (max(-90, min(90, p)), max(-18, min(45, t)))
        r = cam(ip, "/api/servo?" + q); time.sleep(1.5); return "轉到 左右 %s°（正數＝左） 俯仰 %s°（正數＝上）" % (r["pan"], r["tilt"])
    if do == "home":
        cam(ip, "/api/servo?home=1"); time.sleep(1.5); return "已回正"
    if do == "track":
        on = bool(a.get("on", True)); cls = TARGETS.get(str(a.get("target", "人")), 0)
        r = cam(ip, "/api/track?on=%d&cls=%d" % (1 if on else 0, cls)); return ("追蹤「%s」已開始" % a.get("target", "人") if on else "追蹤已停止") if r.get("ok") else "追蹤失敗：%s" % r.get("error")
    if do == "notify":
        r = cam(ip, "/api/notify?on=%d" % (1 if a.get("on", True) else 0)); e = r.get("ev", {})
        return ("通知已%s" % ("開啟" if e.get("on") else "關閉")) + ("" if e.get("hook") or not e.get("on") else "（還沒設定接收的電腦，請先執行 ptcam_host.py notify）")
    if do == "record":
        sec = clamp(a.get("sec"), 5, 600, 30); r = cam(ip, "/api/rec?now=1&sec=%d&tag=agent" % sec); return "開始錄影 %d 秒：%s" % (sec, r["rec"]["file"]) if r.get("ok") else "錄影失敗：%s" % r.get("error")
    if do == "lapse":
        ev = clamp(a.get("every"), 2, 3600, 10); n = clamp(a.get("n"), 0, 1400, 0)
        r = cam(ip, "/api/lapse?every=%d&n=%d&tag=agent" % (ev, n)); return "定時拍照開始：每 %d 秒，%s，資料夾 %s" % (ev, "%d 張" % n if n else "拍到停止", r["lapse"]["dir"]) if r.get("ok") else "定時拍照失敗：%s" % r.get("error")
    if do == "stop":
        cam(ip, "/api/rec?stop=1"); cam(ip, "/api/lapse?stop=1"); return "已停止錄影與定時拍照"
    if do == "look":
        return "畫面：" + describe(vmodel, ip, str(a.get("question") or "畫面裡有什麼？"))
    if do == "status":
        return "狀態：" + state_text(ip)
    return "不認得的操作：%s（略過）" % do


def state_text(ip):
    i = cam(ip, "/api/info"); t, r, l, e = i["trk"], i["rec"], i["lapse"], i["ev"]
    name = {v: k for k, v in TARGETS.items()}.get(t["cls"], str(t["cls"]))
    return "左右 %s°、俯仰 %s°；追蹤%s（對象：%s）；通知%s；%s；%s" % (i["pan"], i["tilt"], "開" if t["on"] else "關", name, "開" if e["on"] else "關",
                                                        "錄影中" if r["on"] else "沒有在錄影", "定時拍照中" if l["on"] else "沒有在定時拍照")


def main():
    ap = argparse.ArgumentParser(description="ptcam 意圖操作（本機 LLM）")
    ap.add_argument("text"); ap.add_argument("--ip", required=True); ap.add_argument("--model", default="qwen3.5:9b"); ap.add_argument("--vmodel", default="qwen2.5vl:3b")
    ap.add_argument("--dry", action="store_true", help="只印出計畫，不執行"); ap.add_argument("--json", action="store_true", help="用 JSON 輸出結果（給測試用）")
    a = ap.parse_args()
    t0 = time.time(); p = plan(a.model, a.text, state_text(a.ip)); t1 = time.time()
    acts = p.get("actions") or []; out = []
    if not a.json:
        print("模型（%.1f 秒）：%s" % (t1 - t0, p.get("say", ""))); print("計畫：" + json.dumps(acts, ensure_ascii=False))
    if not a.dry:
        for x in acts:
            try:
                res = run(a.ip, x, a.vmodel)
            except Exception as e:
                res = "執行失敗：%s" % e
            out.append(res)
            if not a.json:
                print("　→ " + res)
    if a.json:
        print(json.dumps({"plan_s": round(t1 - t0, 1), "say": p.get("say", ""), "actions": acts, "results": out}, ensure_ascii=False))


if __name__ == "__main__":
    main()
