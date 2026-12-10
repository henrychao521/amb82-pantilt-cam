#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ptcam 電腦版程式：在電腦上控制同一個區網裡的所有雲台（AMB82-MINI ＋ ptcam 韌體）。

只用 Python 3 標準函式庫，不必安裝套件。電腦和雲台要連同一個 Wi-Fi（或同一支手機的熱點）。

  python3 ptcam_host.py find                       找出區網裡的雲台
  python3 ptcam_host.py status                     看每一台的狀態
  python3 ptcam_host.py sync                       對時（以這台電腦的時鐘為準）
  python3 ptcam_host.py rec --sec 30 --tag 測試     對時後，所有雲台在同一個時刻開始錄影
  python3 ptcam_host.py stop                       停止錄影與定時拍攝
  python3 ptcam_host.py lapse --every 10 --n 0     定時拍攝（每 10 秒一張；n=0 拍到停止或 1400 張）
  python3 ptcam_host.py track on --cls 0           開始追蹤（0＝人、-1＝任何物件、32＝球…COCO 編號）
  python3 ptcam_host.py track off
  python3 ptcam_host.py servo --pan 20 --tilt 10   轉到指定角度（--home 回正）
  python3 ptcam_host.py pull --out 資料夾           把 SD 卡上的影片、照片抓回電腦（已有的跳過）
  python3 ptcam_host.py log --out 資料夾 --sec 60   把偵測紀錄存成 CSV（每台一個檔）
  python3 ptcam_host.py movie 照片資料夾            把定時拍攝的照片合成縮時影片（需要 ffmpeg）
  python3 ptcam_host.py api "/api/patrol?on=1"    直接呼叫網址介面（預設點、巡航、串流、影像調整等）
  python3 ptcam_host.py notify --on               接收雲台的事件通知（對象出現時雲台會主動通知這台電腦）
        --exec "指令"   每次事件執行這個指令，後面會接上兩個參數：說明文字、照片路徑（沒有照片時是空字串）

不想自動尋找時，用 --ip 指定：  python3 ptcam_host.py --ip 192.168.50.74 --ip 192.168.50.75 status
"""
import argparse, json, os, shlex, shutil, socket, subprocess, sys, time, urllib.parse, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from concurrent.futures import ThreadPoolExecutor

BEACON_PORT = 48282


def get(ip, path, timeout=5.0, raw=False):
    with urllib.request.urlopen("http://%s%s" % (ip, path), timeout=timeout) as r:
        data = r.read()
    return data if raw else json.loads(data.decode("utf-8"))


def find(wait=4.0):
    """聽雲台每 3 秒廣播一次的 UDP 封包：ptcam,<編號>,<IP>,<名稱>"""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if hasattr(socket, "SO_REUSEPORT"):
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
    s.bind(("", BEACON_PORT))
    s.settimeout(0.5)
    found, end = {}, time.time() + wait
    while time.time() < end:
        try:
            data, _ = s.recvfrom(256)
        except socket.timeout:
            continue
        p = data.decode("utf-8", "replace").strip().split(",")
        if len(p) >= 3 and p[0] == "ptcam":
            found[p[2]] = (p[1], p[3] if len(p) > 3 else "")
    s.close()
    return found


def units(args):
    if args.ip:
        return list(args.ip)
    f = find()
    if not f:
        sys.exit("找不到雲台。請確認電腦和雲台連同一個網路，或用 --ip 指定位址。")
    return sorted(f)


def each(ips, fn):
    with ThreadPoolExecutor(max_workers=max(1, len(ips))) as ex:
        return list(zip(ips, ex.map(fn, ips)))


def sync_one(ip):
    """量來回時間，取最短的那幾次估計時鐘差，再請雲台調整。回傳（調整後的誤差毫秒, 來回毫秒）"""
    def measure():
        t0 = time.time() * 1000
        r = get(ip, "/api/time")
        t1 = time.time() * 1000
        return t1 - t0, float(r["t"]) - (t0 + t1) / 2, r["src"]
    rtt, off, src = measure()
    if src == "none" or abs(off) > 5000:
        get(ip, "/api/time?set=%d" % round(time.time() * 1000 + rtt / 2))
    best = min((measure() for _ in range(6)), key=lambda m: m[0])
    get(ip, "/api/time?adj=%d&n=%d" % (round(-best[1]), int(time.time() * 1000)))
    best = min((measure() for _ in range(4)), key=lambda m: m[0])
    return best[1], best[0]


def cmd_find(args):
    for ip, (uid, name) in sorted(find().items()):
        print("%s　%s 號　%s" % (ip, uid, name))


def cmd_status(args):
    for ip in units(args):
        try:
            i = get(ip, "/api/info")
        except Exception as e:
            print("%s　連不上（%s）" % (ip, e)); continue
        r, l, t = i["rec"], i.get("lapse", {}), i.get("trk", {})
        print("%s　%s 號 %s　韌體 %s　時間 %s（%s）　左右 %s° 俯仰 %s°" % (ip, i["id"], i["name"], i["fw"], i["time"] or "未對時", i["time_src"], i["pan"], i["tilt"]))
        print("　　錄影：%s　定時拍攝：%s　偵測：%s" % (
            "錄影中 %s/%s 秒 %s" % (r["elapsed"], r["sec"], r["file"]) if r["on"] else "已預約" if r["armed"] else "待機",
            "進行中，已拍 %s 張（%s）" % (l.get("count"), l.get("dir")) if l.get("on") else "沒有在拍",
            ("追蹤中" if t.get("on") else "只偵測") + "　%.1f 次/秒" % (t.get("fps10", 0) / 10) if t.get("nn") else "沒有啟動"))


def cmd_sync(args):
    ips = units(args)
    for ip, (off, rtt) in each(ips, sync_one):
        print("%s　誤差 %.1f ms（來回 %.0f ms）" % (ip, off, rtt))
    return ips


def cmd_rec(args):
    ips = cmd_sync(args)
    at = round(time.time() * 1000) + 3000
    q = "/api/rec?at=%d&sec=%d&tag=%s" % (at, args.sec, urllib.parse.quote(args.tag))
    for ip, r in each(ips, lambda ip: get(ip, q, timeout=10)):
        print("%s　%s" % (ip, "已預約 " + r["rec"]["file"] if r.get("ok") else r.get("error")))
    print("開錄時刻：%s.%03d，長度 %d 秒" % (time.strftime("%H:%M:%S", time.localtime(at / 1000)), at % 1000, args.sec))


def cmd_stop(args):
    for ip in units(args):
        get(ip, "/api/rec?stop=1"); get(ip, "/api/lapse?stop=1"); print("%s　已停止" % ip)


def cmd_lapse(args):
    ips = cmd_sync(args)
    for ip, r in each(ips, lambda ip: get(ip, "/api/lapse?every=%d&n=%d&tag=%s" % (args.every, args.n, urllib.parse.quote(args.tag)), timeout=10)):
        print("%s　%s" % (ip, "開始，資料夾 " + r["lapse"]["dir"] if r.get("ok") else r.get("error")))


def cmd_track(args):
    for ip in units(args):
        try:
            r = get(ip, "/api/track?on=%d&cls=%d" % (1 if args.state == "on" else 0, args.cls), timeout=20)
            print("%s　%s" % (ip, ("追蹤中" if r["trk"]["on"] else "已停止") if r.get("ok") else r.get("error")))
        except Exception as e:
            print("%s　失敗（%s）" % (ip, e))


def cmd_servo(args):
    q = "home=1" if args.home else "&".join("%s=%d" % (k, v) for k, v in (("pan", args.pan), ("tilt", args.tilt)) if v is not None)
    for ip in units(args):
        r = get(ip, "/api/servo?" + q); print("%s　左右 %s°　俯仰 %s°" % (ip, r["pan"], r["tilt"]))


def download(ip, name, dest):
    if os.path.exists(dest) and os.path.getsize(dest) > 0:
        return False
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    tmp = dest + ".part"
    with urllib.request.urlopen("http://%s/api/get?f=%s" % (ip, name), timeout=60) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f)
    os.replace(tmp, dest)
    return True


def cmd_pull(args):
    for ip in units(args):
        i = get(ip, "/api/info"); base = os.path.join(args.out, "unit%s_%s" % (i["id"], i["board"])); n = 0
        ls = get(ip, "/api/files", timeout=15)
        if not ls.get("ok"):
            print("%s　%s" % (ip, ls.get("error"))); continue
        for f in ls["files"]:
            if f.get("d"):
                for nm in get(ip, "/api/files?d=" + f["n"], timeout=30)["files"]:
                    n += download(ip, f["n"] + "/" + nm, os.path.join(base, f["n"], nm))
            else:
                n += download(ip, f["n"], os.path.join(base, f["n"]))
        print("%s　新抓 %d 個檔　→ %s" % (ip, n, base))


def cmd_log(args):
    ips = units(args); os.makedirs(args.out, exist_ok=True)
    seq = {ip: 0 for ip in ips}; files = {}
    for ip in ips:
        i = get(ip, "/api/info"); seq[ip] = max(0, i["trk"]["log_seq"] - 1)
        p = os.path.join(args.out, "det_unit%s_%s.csv" % (i["id"], time.strftime("%m%d_%H%M%S")))
        files[ip] = open(p, "w", encoding="utf-8"); files[ip].write("seq,t_ms,cls,score,cx,cy,w,h,pan,tilt\n"); print("%s　→ %s" % (ip, p))
    end = time.time() + args.sec
    try:
        while time.time() < end:
            for ip in ips:
                lines = get(ip, "/api/track?log=1&since=%d" % seq[ip], raw=True).decode("utf-8").splitlines()
                seq[ip] = int(lines[0].split("=")[1].split(",")[0])
                for ln in lines[2:]:
                    files[ip].write(ln + "\n")
                files[ip].flush()
            time.sleep(1.0)
    except KeyboardInterrupt:
        pass
    for f in files.values():
        f.close()
    print("座標是千分比（0～1000，畫面左上為 0,0）；t_ms 是 Unix 毫秒。")


def cmd_api(args):
    """直接呼叫網址介面，例如：api "/api/patrol?on=1"。對每一台都送，印出回應。"""
    for ip in units(args):
        try:
            print(ip, json.dumps(get(ip, args.path, timeout=20), ensure_ascii=False))
        except Exception as e:
            print(ip, "失敗：%s" % e)


def cmd_notify(args):
    """把這台電腦設成各雲台的通知對象，然後一直等事件。雲台 POST /ptcam-event（JSON），這裡再去抓照片。"""
    ips = [] if args.listen_only else units(args)
    for ip in ips:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.connect((ip, 80)); me = s.getsockname()[0]; s.close()
        q = "/api/notify?hook=%s:%d&cool=%d" % (me, args.port, args.cool) + ("&on=1" if args.on else "")
        try:
            r = get(ip, q, timeout=20); print("%s　通知送到 %s:%d　%s" % (ip, me, args.port, "已開啟" if r["ev"]["on"] else "尚未開啟（操作頁按「開啟通知」，或加 --on）"), flush=True)
        except Exception as e:
            print("%s　設定失敗（%s）" % (ip, e), flush=True)
    os.makedirs(args.out, exist_ok=True)

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_POST(self):
            try:
                d = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))).decode("utf-8"))
            except Exception:
                self.send_response(400); self.end_headers(); return
            self.send_response(200); self.send_header("Content-Length", "2"); self.end_headers(); self.wfile.write(b"ok")
            e = d.get("event", {}); ip = self.client_address[0]; path = ""
            if e.get("file"):
                path = os.path.join(args.out, "unit%s_%s" % (d.get("unit"), e["file"].replace("/", "_")))
                try:
                    download(ip, e["file"], path)
                except Exception:
                    path = ""
            text = "%s 號 %s：%s%s　%s　左右 %s° 俯仰 %s°" % (d.get("unit"), d.get("name"), "測試通知" if e.get("test") else "看到 " + str(e.get("label")), "" if e.get("test") else "（%s 分）" % e.get("score"),
                                                   e.get("time") or "", d.get("pan"), d.get("tilt"))
            print(text + ("　" + path if path else ""), flush=True)
            if args.exec:
                try:
                    subprocess.run(shlex.split(args.exec) + [text, path], timeout=60)
                except Exception as ex:
                    print("指令執行失敗：%s" % ex, flush=True)

    print("等待事件中（埠 %d），Ctrl-C 結束" % args.port, flush=True)
    try:
        ThreadingHTTPServer(("", args.port), H).serve_forever()
    except KeyboardInterrupt:
        pass


def cmd_movie(args):
    if not shutil.which("ffmpeg"):
        sys.exit("找不到 ffmpeg，請先安裝（macOS：brew install ffmpeg；Windows：winget install ffmpeg）。")
    out = args.out or os.path.join(os.path.dirname(os.path.abspath(args.dir)), os.path.basename(os.path.abspath(args.dir)) + ".mp4")
    subprocess.check_call(["ffmpeg", "-y", "-loglevel", "error", "-framerate", str(args.fps), "-pattern_type", "glob", "-i", os.path.join(args.dir, "*.jpg"),
                           "-c:v", "libx264", "-pix_fmt", "yuv420p", out])
    print("已輸出 " + out)


def main():
    ap = argparse.ArgumentParser(description="ptcam 電腦版程式", formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("--ip", action="append", help="直接指定雲台位址（可重複）；不給就自動尋找")
    sp = ap.add_subparsers(dest="cmd", required=True)
    sp.add_parser("find"); sp.add_parser("status"); sp.add_parser("sync"); sp.add_parser("stop")
    p = sp.add_parser("rec"); p.add_argument("--sec", type=int, default=30); p.add_argument("--tag", default="")
    p = sp.add_parser("lapse"); p.add_argument("--every", type=int, default=10); p.add_argument("--n", type=int, default=0); p.add_argument("--tag", default="")
    p = sp.add_parser("track"); p.add_argument("state", choices=["on", "off"]); p.add_argument("--cls", type=int, default=0)
    p = sp.add_parser("servo"); p.add_argument("--pan", type=int); p.add_argument("--tilt", type=int); p.add_argument("--home", action="store_true")
    p = sp.add_parser("pull"); p.add_argument("--out", default="ptcam_files")
    p = sp.add_parser("log"); p.add_argument("--out", default="ptcam_logs"); p.add_argument("--sec", type=int, default=60)
    p = sp.add_parser("api"); p.add_argument("path")
    p = sp.add_parser("notify"); p.add_argument("--port", type=int, default=48283); p.add_argument("--cool", type=int, default=30); p.add_argument("--on", action="store_true")
    p.add_argument("--out", default="ptcam_events"); p.add_argument("--exec", default=""); p.add_argument("--listen-only", action="store_true", help="不去設定雲台，只接收")
    p = sp.add_parser("movie"); p.add_argument("dir"); p.add_argument("--fps", type=int, default=12); p.add_argument("--out")
    a = ap.parse_args()
    {"find": cmd_find, "status": cmd_status, "sync": cmd_sync, "rec": cmd_rec, "stop": cmd_stop, "lapse": cmd_lapse, "track": cmd_track,
     "servo": cmd_servo, "pull": cmd_pull, "log": cmd_log, "movie": cmd_movie, "notify": cmd_notify, "api": cmd_api}[a.cmd](a)


if __name__ == "__main__":
    main()
