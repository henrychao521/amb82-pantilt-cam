"""AMB82-MINI 開放式 SG90 雲台 v1c（2026-12-10；板托鏡頭端開 micro SD 缺口、壓板唇移到兩側；叉架與底座同 v1b；轉軸座圓由 20 改 18，底面與側軌齊平才能平貼列印平台）。三件列印：底座、叉架、板托。不封閉（先前外殼過熱），板托是獨立模組，之後 MG995 手臂手部可沿用。
板子尺寸取自社群 STEP（joehou45/Amb82-Mini，沒有用游標卡尺量實物）；SG90 尺寸沿用 stem-growth-articles-376/cad/pantilt_cad.py（11-30 量過實物）。

板子座標 b（同 amb82_cad.py）：X＝長邊（-X 鏡頭端、+X USB 端）、Y＝短邊、Z＝厚度（+Z 鏡頭朝向）。
世界座標 w：Z 朝上、左右轉軸＝Z 軸、俯仰轉軸平行 Y、高度 ZT；tilt=0 時鏡頭朝 +X、USB 端朝上；tilt 正＝抬頭。
用法：~/text-to-cad/.venv/bin/python pantilt_open_v1.py [check|export]"""
import sys, json, math
from pathlib import Path
from build123d import *

HERE = Path(__file__).resolve().parent
STEP = Path("/Volumes/Work/stem-growth-articles-376/cad/ref/amb82/AMB82-Mini-PCB.step")
OUT = HERE / "out_pantilt_open_v1c"; OUT.mkdir(parents=True, exist_ok=True)

# ───── 零件尺寸 ─────
S = dict(L=22.8, W=12.4, H=22.7, TAB_LEN=32.4, TAB_T=2.5, TAB_Z=15.7, HOLE_SP=27.8, PILOT=1.8, SHAFT_OFF=5.9,
         TOWER_D=11.8, TOWER_H=4.0, SPLINE_TOP=30.0, SPLINE_D=4.8, HORN_T=1.6, HORN_W=6.2, HORN_R=18.0)
HORN_TOP = S["SPLINE_TOP"] + 0.3
PCB = dict(x0=-4.82, x1=55.18, y0=-11.73, y1=25.77, z0=-11.9, z1=-10.3)
PILLARS = [(-4.6, -2.6, 1.0, 12.0), (50.0, 54.8, -8.0, -2.0), (50.0, 54.8, 19.0, 23.0)]   # 11-30 外殼驗證過、避開排針與背面零件的支撐位置

# ───── 板托參數（板子座標）─────
CLR, RAIL = 0.3, 2.4
PX0, PX1, PY0, PY1 = PCB["x0"] - CLR, PCB["x1"] + CLR, PCB["y0"] - CLR, PCB["y1"] + CLR
YC = (PY0 + PY1) / 2; HW = (PY1 - PY0) / 2 + RAIL            # 板托半寬（到側軌外面）
ZB, ZR = -24.0, -9.0                                          # 側軌底、頂
XA, ZA = 25.0, -15.0                                          # 俯仰轉軸（板子座標）
BOSS = 5.6                                                    # 轉軸座往外凸出
FIN_X = (39.5, 47.5); FIN_T = 1.5; HOOK = 0.7                 # 彈性卡勾：位置、厚、勾住板面的量
REC = 2.0                                                     # 舵盤嵌入深度

# ───── 叉架／底座參數（世界座標）─────
FLOOR = 2.4
Z_SEAT = FLOOR + S["TAB_Z"]                                   # 水平伺服固定耳承面
Z_PL0 = FLOOR + HORN_TOP - REC; PL_T = 4.0; Z_PL1 = Z_PL0 + PL_T
ARM_H = 37.0; ZT = Z_PL1 + ARM_H                              # 轉軸離叉架板頂（板托最大迴轉半徑約 34.6）
ARM_T = S["H"] - S["TAB_Z"] - S["TAB_T"]                      # 4.5：伺服側立板厚＝固定耳到機身頂
Y_BOSS = HW + BOSS
YS_IN = Y_BOSS + (HORN_TOP - REC - S["H"]); YS_OUT = YS_IN + ARM_T      # 伺服側立板
YP_IN = -(Y_BOSS + 0.6); YP_OUT = YP_IN - ARM_T                          # 樞軸側立板


def box(x0, x1, y0, y1, z0, z1): return Pos((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2) * Box(x1 - x0, y1 - y0, z1 - z0)
def cyl_z(x, y, d, z0, z1): return Pos(x, y, (z0 + z1) / 2) * Cylinder(d / 2, z1 - z0)
def cyl_y(x, z, d, y0, y1): return Pos(x, (y0 + y1) / 2, z) * Rot(90, 0, 0) * Cylinder(d / 2, y1 - y0)
def cyl_x(y, z, d, x0, x1): return Pos((x0 + x1) / 2, y, z) * Rot(0, 90, 0) * Cylinder(d / 2, x1 - x0)


def vol_and(a, b):
    try:
        c = a & b; return 0.0 if c is None else abs(c.volume)
    except Exception: return 0.0


def sg90(horn=False):
    s = S
    p = box(0, s["L"], -s["W"] / 2, s["W"] / 2, 0, s["H"]) + box(s["L"] / 2 - s["TAB_LEN"] / 2, s["L"] / 2 + s["TAB_LEN"] / 2, -s["W"] / 2, s["W"] / 2, s["TAB_Z"], s["TAB_Z"] + s["TAB_T"])
    p += cyl_z(s["SHAFT_OFF"], 0, s["TOWER_D"], s["H"] - 0.01, s["H"] + s["TOWER_H"]) + cyl_z(s["SHAFT_OFF"], 0, s["SPLINE_D"], s["H"], s["SPLINE_TOP"])
    if horn: p += cyl_z(s["SHAFT_OFF"], 0, 7.2, s["SPLINE_TOP"] - 3.8, HORN_TOP) + box(s["SHAFT_OFF"], s["SHAFT_OFF"] + s["HORN_R"], -2.8, 2.8, HORN_TOP - s["HORN_T"], HORN_TOP)
    return p


# ═════ 板托（板子座標）═════
def make_cradle():
    c = Part()
    for sgn, y_in in ((-1, PY0), (1, PY1)):
        y0, y1 = sorted((y_in, y_in + sgn * RAIL))
        c += box(PX0 - RAIL, PX1, y0, y1, ZB, ZR)                                  # 側軌（在板子外形之外，不碰排針）
        yb0, yb1 = sorted((y_in + sgn * RAIL, y_in + sgn * (RAIL + BOSS)))
        c += box(XA - 21.0, XA + 10.0, yb0, yb1, ZA - 5.5, ZA + 5.5) + cyl_y(XA, ZA, 18.0, yb0, yb1)   # 轉軸座（往外加厚，螺絲不會穿進排針區）
        for x0 in (PX0 - RAIL, PX1 - 6.0):                                         # 預留卡榫耳（之後加遮罩或外蓋用）：外側 4 個、各一個 4×2 貫穿槽
            e0, e1 = sorted((y_in + sgn * RAIL, y_in + sgn * (RAIL + 4.0)))
            c += box(x0, x0 + 6.0, e0, e1, ZB, ZB + 3.5)
            c -= box(x0 + 1.0, x0 + 5.0, min(e0, e1) + 1.0, max(e0, e1) - 1.0, ZB - 1, ZB + 4.5)
    c += box(PX0 - RAIL, PX0, PY0 - RAIL, PY1 + RAIL, ZB, ZR)                       # 鏡頭端端牆
    x0, x1, y0, y1 = PILLARS[0]; c += box(PX0 - 0.01, x1, y0, y1, ZB, -16.0)        # 鏡頭端托板柱的柱腳（只在中段；兩側 x=-3.2 起就是排針，不能有底樑）
    c += box(50.0, 54.8, PY0 - RAIL, PY1 + RAIL, ZB, -16.0)                         # USB 端底樑（背面中間全開：散熱、插杜邦線）
    for x0, x1, y0, y1 in PILLARS: c += box(x0, x1, y0, y1, -16.01, PCB["z0"])      # 托板柱
    c -= box(PX0 - RAIL - 1, PX0 + 0.01, -3.0, 17.0, PCB["z0"], ZR + 1)             # v1c：micro SD 缺口（卡座 y -0.9..15.1，卡從板端插拔）
    for y0, y1 in ((-8.5, -3.5), (17.5, 22.7)):                                     # v1c：壓板唇移到缺口兩側（避開排針焊點 y<=-9.1、y>=23.2）
        c += box(PX0 - 0.01, PX0 + CLR + 0.6, y0, y1, PCB["z1"] + 0.2, ZR)
    c -= box(50.5, PX1 + 1, PY0 - RAIL - 1, PY1 + RAIL + 1, -11.5, ZR + 1)          # 側按鍵缺口（兩側）
    for sgn, y_in in ((-1, PY0), (1, PY1)):                                        # 彈性卡勾：側軌切兩道縫變懸臂，內面加勾
        y0, y1 = sorted((y_in - sgn * 0.01, y_in + sgn * (RAIL + 0.01)))
        for xs in (FIN_X[0] - 1.0, FIN_X[1]): c -= box(xs, xs + 1.0, y0 - 0.5, y1 + 0.5, ZB + 2.0, ZR + 1)
        t0, t1 = sorted((y_in + sgn * FIN_T, y_in + sgn * (RAIL + 0.5)))
        c -= box(FIN_X[0], FIN_X[1], t0, t1, ZB + 2.0, ZR + 1)                      # 懸臂削薄到 1.5
        f0, f1 = sorted((y_in, y_in + sgn * FIN_T))
        c += box(FIN_X[0], FIN_X[1], f0, f1, ZR - 0.01, ZR + 1.4)                   # 懸臂加高
        pts = [(0, PCB["z1"] + 0.25), (-sgn * HOOK, PCB["z1"] + 0.25), (-sgn * HOOK, PCB["z1"] + 0.7), (0, ZR + 1.4)]
        hook = extrude(Plane.YZ * Polygon(*pts, align=None), FIN_X[1] - FIN_X[0])
        c += Pos(FIN_X[0], y_in, 0) * hook
    # 伺服側（板子 -Y 側）：舵盤槽＋中心螺絲孔＋舵盤自攻底孔
    ys = PY0 - RAIL - BOSS
    c -= box(XA - 18.8, XA + 3.9, ys - 0.01, ys + REC, ZA - 3.3, ZA + 3.3) + cyl_y(XA, ZA, 7.8, ys - 0.01, ys + REC)
    c -= cyl_y(XA, ZA, 4.5, ys, PY0 + 0.5)
    for d in (8.5, 12.5): c -= cyl_y(XA - d, ZA, 1.5, ys + REC - 0.01, ys + REC + 5.5)
    # 樞軸側（板子 +Y 側）：M3 自攻底孔
    yp = PY1 + RAIL + BOSS
    c -= cyl_y(XA, ZA, 2.6, yp - 7.0, yp + 0.01)
    return c


def board():
    return import_step(str(STEP))


def to_world(part, tilt=0.0):      # 板子座標 → 世界：轉軸點移到原點；Xb→Zw、Zb→Xw、Yb→-Yw；再繞 Y 俯仰
    return Pos(0, 0, ZT) * Rot(0, -tilt, 0) * Rot(0, 0, 180) * Rot(0, -90, 0) * Pos(-XA, -YC, -ZA) * part


# ═════ 叉架（世界座標）═════
def make_yoke():
    y = box(-15, 15, YP_OUT, YS_OUT + 10.0, Z_PL0, Z_PL1)
    y = fillet(y.edges().filter_by(Axis.Z), 5.0)
    y -= box(-3.3, 3.3, -0.01, 18.8, Z_PL0 - 0.01, Z_PL0 + REC) + cyl_z(0, 0, 7.8, Z_PL0 - 0.01, Z_PL0 + REC)     # 水平舵盤槽（長臂朝 +Y）
    y -= cyl_z(0, 0, 4.5, Z_PL0 - 1, Z_PL1 + 1)
    for d in (8.5, 12.5): y -= cyl_z(0, d, 1.5, Z_PL0 + REC - 0.01, Z_PL1 - 0.4)
    arm = box(-12, 12, YS_IN, YS_OUT, Z_PL1 - 0.01, ZT + 12.0)                                                     # 伺服側立板
    arm -= box(-S["W"] / 2 - 0.2, S["W"] / 2 + 0.2, YS_IN - 1, YS_OUT + 1, ZT - (S["L"] - S["SHAFT_OFF"]) - 0.3, ZT + S["SHAFT_OFF"] + 0.3)
    zc = ZT - (S["L"] / 2 - S["SHAFT_OFF"])
    for dz in (-S["HOLE_SP"] / 2, S["HOLE_SP"] / 2): arm -= cyl_y(0, zc + dz, S["PILOT"], YS_IN - 1, YS_OUT + 1)
    for x0 in (-12.0, 8.0):                                                                                       # 外側三角肋（板托在內側迴轉，肋放外側）
        arm += Pos(x0, YS_OUT, Z_PL1) * extrude(Plane.YZ * Polygon((0, 0), (10, 0), (0, 14), align=None), 4.0)
    piv = box(-9, 9, YP_OUT, YP_IN, Z_PL1 - 0.01, ZT + 8.0) - cyl_y(0, ZT, 3.4, YP_OUT - 1, YP_IN + 1)             # 樞軸側立板（M3 過孔）
    return y + arm + piv


# ═════ 底座（世界座標）═════
def make_base():
    b = fillet(box(-35, 35, -35, 35, 0, FLOOR).edges().filter_by(Axis.Z), 5.0)
    bx0, bx1 = -S["SHAFT_OFF"], S["L"] - S["SHAFT_OFF"]; xc = (bx0 + bx1) / 2
    ring = cyl_z(0, 0, 52.0, FLOOR - 0.01, Z_PL0 - 0.4) - cyl_z(0, 0, 47.0, FLOOR - 1, Z_PL0 + 1)                  # 承靠圓環（頂面離叉架板 0.4，貼鐵氟龍膠帶減少晃動）
    ring -= box(-40, 40, -8, 8, FLOOR + 0.01, 22.0) + box(xc - 8, xc + 8, -40, 40, FLOOR + 0.01, 22.0)             # 四個開窗：走線、散熱
    blk = box(xc - 19.0, xc + 19.0, -9.5, 9.5, FLOOR - 0.01, Z_SEAT)
    blk -= box(bx0 - 0.3, bx1 + 0.3, -S["W"] / 2 - 0.3, S["W"] / 2 + 0.3, FLOOR, Z_SEAT + 1)
    blk -= box(xc - 20, xc + 20, -3.0, 3.0, FLOOR, 9.0)                                                            # 兩端出線槽（不確定線從哪一端出，兩端都開）
    for dx in (-S["HOLE_SP"] / 2, S["HOLE_SP"] / 2): blk -= cyl_z(xc + dx, 0, S["PILOT"], Z_SEAT - 8.0, Z_SEAT + 1)
    b += ring + blk
    for sx in (-1, 1):
        for sy in (-1, 1): b -= cyl_z(sx * 29, sy * 29, 4.5, -1, FLOOR + 1)                                        # 四角 M4 固定孔
        for sy in (-1, 1): b -= box(sx * 14 - 4, sx * 14 + 4, sy * 31.5 - 1.5, sy * 31.5 + 1.5, -1, FLOOR + 1)     # 束帶槽（綁在桿子或層板上）
    return b


def pan_servo(): return Pos(-S["SHAFT_OFF"], 0, FLOOR) * sg90(horn=False)
def tilt_servo():   # 區域 (x,y,z) → 世界 (y, -z, -x)：軸朝 -Y（指向板托）、機身往下
    return Pos(0, YS_IN + S["H"], ZT + S["SHAFT_OFF"]) * Rot(0, 90, 0) * Rot(90, 0, 0) * sg90(horn=False)


def bb(p): b = p.bounding_box(); return [round(v, 1) for v in (b.min.X, b.max.X, b.min.Y, b.max.Y, b.min.Z, b.max.Z)]


def check():
    cr, yk, bs, bd = make_cradle(), make_yoke(), make_base(), board()
    r = {"板托 外形": bb(cr), "叉架 外形": bb(yk), "底座 外形": bb(bs), "轉軸高度": round(ZT, 1), "總高(tilt0)": bb(to_world(cr))[5]}
    r["板托×板子 干涉"] = round(vol_and(cr, bd), 2)
    ps, ts = pan_servo(), tilt_servo()
    r["俯仰伺服 外形"] = bb(ts)
    r["底座×水平伺服"] = round(vol_and(bs, ps), 2); r["叉架×俯仰伺服"] = round(vol_and(yk, ts), 2); r["叉架×底座"] = round(vol_and(yk, bs), 2); r["叉架×水平伺服"] = round(vol_and(yk, ps), 2)
    sweep = {}
    for t in range(-90, 91, 15):
        cw = to_world(cr, t); bw = to_world(bd, t)
        sweep[t] = [round(vol_and(cw, yk), 2), round(vol_and(bw, yk), 2), round(vol_and(cw, ts), 2), round(vol_and(cw, bs), 2)]
    r["俯仰掃動 [板托×叉架, 板子×叉架, 板托×俯仰伺服, 板托×底座]"] = sweep
    json.dump(r, open(OUT / "check_result.json", "w"), ensure_ascii=False, indent=1)
    for k, v in r.items(): print(k, v)


def export():
    cr, yk, bs = make_cradle(), make_yoke(), make_base()
    for n, p in (("板托", cr), ("叉架", yk), ("底座", bs)):
        export_stl(p, str(OUT / f"pt_open_v1c_{n}.stl")); export_step(p, str(OUT / f"pt_open_v1c_{n}.step"))
    prev = OUT / "preview"; prev.mkdir(exist_ok=True)
    for tag, t in (("t0", 0), ("down45", -45)):
        d = prev / tag; d.mkdir(exist_ok=True)
        for n, p in (("_base", bs), ("_yoke", yk), ("_cradle", to_world(cr, t)), ("_board", to_world(board(), t)), ("_pan_servo", pan_servo()), ("_tilt_servo", tilt_servo())):
            export_stl(p, str(d / f"{n}.stl"))
    print("已輸出", OUT)


if __name__ == "__main__":
    {"check": check, "export": export}[sys.argv[1] if len(sys.argv) > 1 else "check"]()
