"""白底角色图 → 引擎认的三张资产（`NN_mp.png` / `NN_icon.png` / `NN_big.png`），一条命令出齐。

规格不是我们定的，是从**已发货 APK 的全量官方资产**量出来的（`_mp` n=149、`_icon` n=149、
`1080/` n=133，2026-10-26 重测；口径 = alpha≥8 的包围盒，逐张量，不抽样）：

| 我们产的文件 | 引擎要的路径 | 画布 | 落位 / 掩码（实测） |
|---|---|---|---|
| `NN_mp.png` | `assets/char/NN_mp.png` | 895×873 RGBA 透明底 | 脚底行 **766**（146/149，= .8774 行比，是一条硬不变量）、头顶行 **86**（众数 46/149）、人物高 **680**（同一批众数）；不透明占比中位 .387（p25 .343 / p75 .443） |
| `NN_icon.png` | `assets/char/NN_icon.png` | 170×170 RGBA | alpha = **菱形** `|x-84.5|+|y-84.5| ≤ 85`（99/99 全中，含 169/170 两种高度）；包围盒铺满整张（bw=bh=100%）、不透明占比 .506~.511；脸部细节重心落在 **0.523** 行比（样本 0_icon .522 / 7_icon .524） |
| `NN_big.png` | `assets/char/1080/NN.png` | 1800×1800 RGBA 透明底 | **分风格两档**，见 `BIG_PRESETS`：等身档 = 官方中位（脚底 .973 / 高 .943 / 不透明 .270）；Q 版档 = 脚底压在**屏底折线**（画布 1235，量自 25p 真机倍率）、头顶行由人物高决定 |

`_mp` 那一档以前写的是「脚底 703 / 高 578」—— 那是拿"内容高 578"倒推出来的伪中位数，
和 149 张官方图里 146 张都落在 766 这一行对不上（差 63 px ⇒ 人物整张偏上，
正是需求方说的「位置偏左上角」）。

立绘为什么要分两档：官方 133 张里既有等身立绘也有短身角色（83、92 号内容高只有 .62/.66）。
把 Q 版人物按等身中位（高 .943）凑，几何上"合中位"，观感却是头大压屏 ——
量出来的差别全在不透明占比（我们 .454 vs 等身中位 .270 vs 短身簇 .11~.20）。
所以规格的正确取法是**先认风格、再取那一档的落位**，不是手调一个系数。
但 25p 真机把这条推翻了一半：**光贴 83/92 号的框不够** —— 那两张是"等身小人"，把它们那套
脚底 .83 的框给一张头占身高 45% 的 Q 版图，屏上就是"头从屏高 27% 处才开始、脚出屏 443 像素、
只剩上半身"（需求方 2026-10-27 判词，量法见 `报告.md` §16.19）⇒ Q 版档改成钉
"脚底 = 屏底折线"，头顶行留给高度决定（25t 起 1000 高 ⇒ 头顶在画布 230 行 = 屏高 21.5%，
不再复刻等身簇那一行 .022 —— 一只整只都要进屏的 Q 版，物理上不可能同时守住那两行）。

三张不是同一张图放大 —— 引擎在**不同页面按不同路径**要图（25p 真机日志逐条数过）：
选人页 tiles 要 `_icon`、右侧人像要 `char/1080/<id>.png`（`角色图：已提供 char/1080/98.png`），
**整份日志一次都没要过 `_mp`**（`_mp` 是别的页面加载的）。少给一张、或者把 `_mp` 的字节当立绘交出去，
立绘就会又小又偏。

抠图口径：**只删和四条边连成一片的白**，角色身上的白（蕾丝、围裙）一个像素不动；
不重画、不加笔触、不改颜色 —— 交付物与原图唯一的差别是 alpha 通道。
"""
import argparse
import sys

import numpy as np
from PIL import Image
from scipy import ndimage

MP_CANVAS = (895, 873)
MP_FEET, MP_HEIGHT = 766, 680         # 官方 n=149：脚底行 146/149 压在 766，头顶行众数 86
MP_COVERAGE = (0.343, 0.443)          # 官方 _mp 不透明占比 p25..p75
ICON_SIDE = 170
ICON_TARGET = 0.523                   # 官方头像细节重心行比
# 官方 131 张 `_icon` 全量量出来的两条硬不变量（2026-10-28 重测，口径 = α>127 落在菱形里）：
#   菱形填充 min .988（131/131 ≥ .988）、整张不透明占比 .500~.504、包围盒铺满四条边；
#   细节重心（在**成品 icon** 上量）中位 .514、p05 .475、p95 .551。
# 为什么官方能张张铺满：`_icon` **不是抠好的胸像**，是"原画直接裁一块再压菱形掩码"，
# 背景跟着进来 ⇒ 菱形里没有洞（0_icon 顶尖是淡紫背景、中心是脸的白）。
# 我们的源是白底抠图 ⇒ 铺满只能靠"头发/肩把菱形盖住"，所以取景框必须**按头高定**、
# 而不是按人物高的百分比定：27 轮第一版按 0.58~0.68×人物高 出框，七张全糊成一格全身照
# （脸只占画布 20~30%，官方 0 号是 62%），菱形填充 .739~.967 ⇒ 选人页格子里人物偏小。
ICON_FILL_MIN = 0.988                 # 官方 min，低于这条就是"格子里有洞"
ICON_CENTROID_BAND = (0.475, 0.551)   # 官方 icon 细节重心 p05~p95
ICON_HEAD_FILL = 0.62                 # 头高 / 画布高：官方 0_icon 头占 10~115 行 = .62，已验收的 98 = .55
ICON_HEAD_TOP_MARGIN = 0.06           # 头顶压在画布 6% 行（官方 0_icon 实测 10/170）
# 头高 / 人物高（**含头发**，逐张从 27 轮那张带行号的 `_mp` 拼图上量出来的，不是猜的）：
#   full  = 100 号 .19 / 101 号 .21 / 103 号 .19 / 104 号 .21 / 105 号 .22 / 106 号 .18 ⇒ 取 .20
#   chibi = 98 号头（含帽子与两侧垂发）230/677 = .34
HEAD_FRACTION = {"full": 0.20, "chibi": 0.34}
BIG_CANVAS = (1800, 1800)
# 立绘两档。feet/height 是 1800 画布上的行号。两档的定法不同，别混着看：
#   full  = 官方 n=133 等身簇的**中位落位**（脚底 .973 / 高 .943），照官方素材量出来的；
#   chibi = 官方 n=97 的**头顶行中位**（.022 ⇒ 画布 40）+ 引擎画布→屏幕的**固定倍率**折出来的那条屏底折线。
# 25p 真机量过：选人页右侧把 1800 画布按 0.75×(屏高/960) 等比画（平板横 1.667 / 纵 1.669 两轴各自对上），
# 画布顶落在设计 y≈34 ⇒ **画布第 1235 行 = 屏幕底边**（设计高度恒 960，这条折线不随设备变）。
# Q 版按等身簇凑高会"头大压屏"，按 92/83 号的框落位又整体下沉 ⇒ 只能钉在"头顶=官方头顶行、脚底=屏底折线"。
BIG_PRESETS = {
    # 等身：官方 n=133 中位（.973 / .943），不透明占比中位 .270
    "full": {"feet": 1751, "height": 1697, "coverage": (0.216, 0.361)},
    # Q 版：脚底压在屏底折线 1235 以内，整只（含鞋）都要在屏内。
    #   25t 把 1190 降到 1000 —— 需求方对 25s 的判词是「角色确实太大了（我看着很大导致模糊）」，
    #   而「糊」的另一半来自源图只有 607px（真机等效放大 3.27 倍）⇒ 这一版同时换高清源（1313px）：
    #   1000/1313 = 画布 0.76 倍（**缩**），真机等效 1.27 倍 ⇒ 变小与变清晰是同一件事的两面。
    #   ⚠️ 这一档钉的是脚底，头顶行 = feet − height 是**结果**不是约束（等身簇那条 .022 我们
    #   本来就不复刻）⇒ 改 height 要连带看 `gen_custom_partners.py` 的 chibi `top` 带。
    #   25v（25t 验收通过后的唯一瑕疵「要再往左上一点点，上偏多」）：feet 1230→1190、dx 0→−20。
    #   折成真机是 40×1.27 ≈ 51 px 上移、20×1.27 ≈ 25 px 左移（比例 2:1 = 「上偏多」）；
    #   脚底仍 ≤ 屏底折线 1235，头顶行 190/1800=0.106 仍在那条 0.16 带内。
    "chibi": {"feet": 1190, "height": 1000, "dx": -20, "coverage": (0.08, 0.20)},
}
BIG_FEET, BIG_HEIGHT = BIG_PRESETS["full"]["feet"], BIG_PRESETS["full"]["height"]
# 真机等效放大倍率 = 画布倍率 × 画布→屏幕倍率。25q 踩过一次：只量画布倍率的话，
# 607px 的源凑 1190 高 = 画布 1.95 倍，看着很安全，可屏幕还要再乘 1.669 ⇒ 真机 3.26 倍 ⇒ 糊。
# 所以闸门量的是**真机那一级**，超过就点名（糊不拦停，但必须让人当场知道并给退路）。
SELECT_DRAW_SCALE = 1.669             # 25p 真机量出的 立绘画布→屏幕 倍率（_mp 的卡片倍率未量）
BIG_MAX_EFFECTIVE_UPSCALE = 2.0       # 真机等效放大超过这个倍率，肉眼开始看得出发虚
MAX_UPSCALE_SOURCE_HEIGHT = {         # 反推：每一档想要的源人物高（≥ 这个数就不会被点名）
    style: round(BIG_PRESETS[style]["height"] * SELECT_DRAW_SCALE / BIG_MAX_EFFECTIVE_UPSCALE)
    for style in BIG_PRESETS
}
KEEP_ALPHA = 8


def cut(rgb, tol, feather=0.8):
    """近白掩码 → 连通域 → 删触边域 → 膨胀 1px → 羽化 → 去白染 F=(C-(1-a)*255)/a。"""
    h, w, _ = rgb.shape
    border = np.zeros((h, w), dtype=bool)
    border[[0, h - 1], :] = True
    border[:, [0, w - 1]] = True
    lab, _ = ndimage.label((255.0 - rgb).max(axis=2) <= tol)
    bg = np.isin(lab, list(set(np.unique(lab[border])) - {0}))
    alpha = (~ndimage.binary_dilation(bg, iterations=1)).astype(np.float32) * 255.0
    if feather:
        alpha = ndimage.gaussian_filter(alpha, feather)
    a = np.clip(alpha / 255.0, 1e-3, 1.0)[..., None]
    fg = np.clip((rgb - (1.0 - a) * 255.0) / a, 0, 255)
    return np.dstack([fg.astype(np.uint8), alpha.astype(np.uint8)]), int(bg.sum())


def looks_like_cutout(path) -> bool:
    """透明底判定：图四周 4 px 一圈里 α≤8 的占比 > 0.8（占比打出来，判错能当场看见）。

    为什么这个函数必须存在于**出图这一层**：白底抠图那条路对一张已经抠好底的图会
    "找不到和四条边连成一片的白"⇒ `背景像素 0`、包围盒从人物变成**整张画布**，
    落位与密度跟着一起偏。25v 踩过：直接拿上一轮的 `cutout.png` 跑、没带 `--from-cutout`，
    打印就成了 `人物包围盒 1024x1536`（源其实是 966x1313）、立绘不透明占比 0.206（该是 0.153）。
    """
    with Image.open(path) as opened:
        img = opened.convert("RGBA")
    width, height = img.size
    band = 4
    ring = (list(img.crop((0, 0, width, band)).getdata())
            + list(img.crop((0, height - band, width, height)).getdata())
            + list(img.crop((0, band, band, height - band)).getdata())
            + list(img.crop((width - band, band, width, height - band)).getdata()))
    if not ring:
        return False
    transparent = sum(1 for pixel in ring if pixel[3] <= 8) / len(ring)
    print(f"  原图周边一圈 α≤8 占比 {transparent:.2f}"
          f" ⇒ {'透明底（跳过抠图）' if transparent > 0.8 else '白底（走抠图）'}")
    return transparent > 0.8


def kill_pockets(rgba, seeds, tol):
    """发丝与身体之间"封闭的背景口袋"和白色服饰同色同形，自动判据分不开 ⇒ 只能按坐标点名删。"""
    rgb, al = rgba[..., :3].astype(np.float32), rgba[..., 3].astype(np.float32)
    lab, _ = ndimage.label((255.0 - rgb).max(axis=2) <= tol)
    out = al.copy()
    for x, y in seeds:
        k = lab[y, x]
        if k == 0:
            print(f"  种子 ({x},{y}) 不在任何近白域里 —— 坐标写错了？", file=sys.stderr)
            continue
        out[lab == k] = 0.0
    out = ndimage.gaussian_filter(out, 0.6)
    rgb2 = np.where((out > 0.5)[..., None], rgb, 0.0)
    return np.dstack([rgb2.astype(np.uint8), out.astype(np.uint8)])


def bbox(img_rgba):
    ys, xs = np.where(img_rgba[..., 3] > KEEP_ALPHA)
    return int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1


def detail_centroid(gray_win):
    gx = np.abs(np.diff(gray_win, axis=1)).mean(axis=1)
    gy = np.abs(np.diff(gray_win, axis=0)).mean(axis=0)
    e = np.convolve(gx[:len(gy)] + gy, np.ones(9) / 9, mode="same")
    if e.sum() <= 0:
        return np.nan
    return float((e * np.arange(len(e))).sum() / e.sum()) / len(e)


def diamond_mask(side):
    ss = 4
    yy, xx = np.mgrid[0:side * ss, 0:side * ss].astype(float)
    d = np.abs(xx - (side * ss - 1) / 2) + np.abs(yy - (side * ss - 1) / 2)
    ramp = np.clip(side * ss / 2 - d, 0, 1) * 255
    return np.array(Image.fromarray(ramp.astype("uint8")).resize((side, side), Image.BOX), float) / 255


def icon_window(M, style, head=None):
    """头像取景框：按「头在格子里占 0.62」定，再在附近找菱形铺得最满的那一档。

    返回 `(side, x, y, 头框, 说明)`。为什么不能沿用"人物高的百分比"：`_icon` 与 `_mp` 是
    两张独立资产（官方 0 号的 icon 比它的 mp 紧得多），唯一稳定的是**头占格子的比例**。
    `head=(top,bottom,cx)` = 人工定头框的退路（构图特殊、自动档认歪时用）。
    """
    a = M[..., 3] > KEEP_ALPHA
    cx0, cy0, cx1, cy1 = bbox(M)
    fig_h = cy1 - cy0
    if head:
        top, bottom, hcx = head
        head_h = bottom - top
        how = "人工头框"
    else:
        top = cy0                                   # 头顶 = 包围盒第一行（含发饰）
        head_h = round(HEAD_FRACTION[style] * fig_h)
        bottom = top + head_h
        band = np.where(a[top:bottom, :].any(axis=0))[0]
        hcx = int((band.min() + band.max()) / 2)     # 头中心 = 头那一段的横向中点（不是整只的中点）
        how = f"自动头框（{style} 档头高 {HEAD_FRACTION[style]:.2f}×人物高）"
    side0 = round(head_h / ICON_HEAD_FILL)
    dm = diamond_mask(ICON_SIDE) > 0.5
    yy, xx = np.nonzero(dm)
    g = 0.299 * M[..., 0] + 0.587 * M[..., 1] + 0.114 * M[..., 2]
    best = None
    # side **不搜**：「头占画布 0.62」就是要钉住的那条（官方 0_icon 头顶 10 行、下巴 115 行 / 170）。
    # 一旦让"铺满率"进目标函数，框会被越拉越大去套裙子 —— 27 轮第一版七张全糊成全身照
    # （脸只占画布 20~30%，官方是 62%）就是这么来的。只在小邻域里挪框的位置：
    # 上下（往上留一点空、往下最多让下巴落到中线）与左右（头发往哪边飘就往哪边偏）。
    side = side0
    for y in range(max(0, top - int(0.20 * side)), min(top + int(0.10 * side), M.shape[0] - side) + 1, 2):
        for dx in range(-int(0.12 * side), int(0.12 * side) + 1, 2):
            x = min(max(0, hcx - side // 2 + dx), M.shape[1] - side)
            win_a = a[y:y + side, x:x + side]
            if win_a.shape != (side, side):
                continue
            # 菱形铺满率按整分辨率采样（比先缩放再量快一个量级，误差 <0.01）
            fill = float(win_a[yy * side // ICON_SIDE, xx * side // ICON_SIDE].mean())
            r = detail_centroid(g[y:y + side, x:x + side])
            if not np.isfinite(r):
                continue
            in_band = ICON_CENTROID_BAND[0] <= r <= ICON_CENTROID_BAND[1]
            key = (0 if in_band else 1, -fill, abs(r - ICON_TARGET))
            if best is None or key < best[0]:
                best = (key, side, x, y, fill, r)
    if best is None:
        raise SystemExit(f"头像取景失败：头框 {top}~{bottom}、side≈{side0} 一个候选都没落进画布"
                         f"（{M.shape[1]}×{M.shape[0]}）⇒ 用 --head top,bottom,cx 人工给一颗头")
    _, side, x, y, fill, r = best
    return side, x, y, (top, bottom, hcx), f"{how} 头 {top}~{bottom}（{head_h}px）中心 x {hcx}"


def compose(fig, canvas, height, feet_row, dx=0):
    """人物按官方口径落位：缩到 height 高、脚底压在 feet_row、水平居中后再平移 dx（负=往左）。"""
    scale = height / fig.size[1]
    scaled = fig.resize((max(1, round(fig.size[0] * scale)), height),
                        Image.LANCZOS, reducing_gap=3.0)
    out = Image.new("RGBA", canvas, (0, 0, 0, 0))
    out.paste(scaled, ((canvas[0] - scaled.size[0]) // 2 + dx, feet_row - height), scaled)
    return out, scale


def report_placement(name, img, canvas, feet_row, dx=0):
    x0, y0, x1, y1 = bbox(img)
    a = np.asarray(img, float)
    print(f"{name} 画布 {canvas[0]}×{canvas[1]} 内容 ({x0},{y0},{x1},{y1}) "
          f"头顶行 {y0} 脚底行 {y1}（锚 {feet_row}）高 {y1 - y0} 宽 {x1 - x0} "
          f"中心 x {(x0 + x1) / 2:.0f}（画布中 {canvas[0] / 2:.0f} ＋ 平移 {dx:+d}）"
          f"不透明占比 {(a[..., 3] / 255).mean():.3f}")
    return y1 - y0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("src")
    ap.add_argument("--id", type=int, required=True, dest="cid")
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--tol", type=float, default=14.0, help="离纯白的容差，默认 14（6→28 保留面积只动 1 个百分点）")
    ap.add_argument("--seeds", default="", help="要删的背景口袋坐标，形如 438,370;451,441")
    ap.add_argument("--style", choices=sorted(BIG_PRESETS), default="full",
                    help="立绘按哪一档落位：full=等身（官方 n=133 中位），"
                         "chibi=Q 版（头顶压在官方头顶行、脚底压在屏底折线）。选错就是「头大压屏」。")
    ap.add_argument("--head", default="",
                    help="人工指定头框 `_mp` 画布坐标：头顶行,下巴行,头中心 x。"
                         "自动档认歪（构图特殊、武器挡脸、双人）时用；不给就按风格档的头高比例自动认。")
    ap.add_argument("--from-cutout", action="store_true",
                    help="src 已经是抠好底的 RGBA（如早几轮存的 cutout.png）：跳过抠图，"
                         "只按官方口径重新落位。改了落位常数、手头又没有白底原图时用这条。")
    a = ap.parse_args(argv)
    seeds = [tuple(int(v) for v in s.split(",")) for s in a.seeds.split(";") if s.strip()]

    if a.from_cutout:
        rgba = np.asarray(Image.open(a.src).convert("RGBA"), dtype=np.float32)
        bg_px = int((rgba[..., 3] <= KEEP_ALPHA).sum())
    else:
        if looks_like_cutout(a.src):
            print("  ★上面这一圈 α≤8 占比 >0.8 ⇒ 这张已经是抠好底的图，但这一遍走的是白底抠图路"
                  "（包围盒会变成整张画布、落位与密度一起偏）。要按官方口径重落位就加 --from-cutout。",
                  file=sys.stderr)
        rgb = np.asarray(Image.open(a.src).convert("RGB"), dtype=np.float32)
        rgba, bg_px = cut(rgb, a.tol)
        if seeds:
            rgba = kill_pockets(rgba, seeds, a.tol)
    img = Image.fromarray(rgba.astype("uint8"), "RGBA")
    x0, y0, x1, y1 = bbox(rgba)
    fig = img.crop((x0, y0, x1, y1))
    print(f"原图 {int(rgba.shape[1])}x{int(rgba.shape[0])}  背景像素 {bg_px}  保留 {(rgba[...,3]>KEEP_ALPHA).sum()}  "
          f"人物包围盒 {fig.size[0]}x{fig.size[1]}  风格档 {a.style}")

    mp, _ = compose(fig, MP_CANVAS, MP_HEIGHT, MP_FEET)
    M = np.asarray(mp, float)
    cx0, cy0, cx1, cy1 = bbox(M)
    report_placement(f"{a.cid}_mp.png", M, MP_CANVAS, MP_FEET)

    head = tuple(int(v) for v in a.head.split(",")) if a.head else None
    if head and len(head) != 3:
        raise SystemExit("--head 要三颗整数：头顶行,下巴行,头中心 x（都在 _mp 画布上，27 轮那张带行号的拼图上量）")
    side, x, y, (htop, hbot, hcx), how = icon_window(M, a.style, head)
    win = mp.crop((x, y, x + side, y + side)).resize((ICON_SIDE, ICON_SIDE), Image.LANCZOS, reducing_gap=3.0)
    A = np.asarray(win, float)
    A[..., 3] *= diamond_mask(ICON_SIDE)
    A[..., :3] = np.where(A[..., 3:4] > 0, A[..., :3], 0)
    icon = Image.fromarray(A.astype("uint8"), "RGBA")
    Ai = np.asarray(icon, float)
    dm = diamond_mask(ICON_SIDE) > 0.5
    fill = float(((Ai[..., 3] > 127) & dm).sum()) / float(dm.sum())
    gi = 0.299 * Ai[..., 0] + 0.587 * Ai[..., 1] + 0.114 * Ai[..., 2]
    r = detail_centroid(gi)
    bx0, by0, bx1, by1 = bbox(Ai)
    print(f"{a.cid}_icon.png {how} ⇒ 取景 ({x},{y},{x+side},{y+side}) "
          f"头/框 {(hbot-htop)/side:.2f}（目标 {ICON_HEAD_FILL}）"
          f" 菱形填充 {fill:.3f} 不透明 {(Ai[...,3]/255).mean():.3f} 包围盒铺边 "
          f"{(bx0==0)+(by0==0)+(bx1==ICON_SIDE)+(by1==ICON_SIDE)}/4 细节重心 {r:.3f}")
    print(f"  官方 131 张口径：菱形填充 min .988（=背景跟着进来）｜不透明 .500~.504｜"
          f"细节重心 p05~p95 = .475~.551｜头占画布 ~{ICON_HEAD_FILL:.2f}")
    if fill < ICON_FILL_MIN:
        print(f"  ⚠ WARN 菱形里有洞（填充 {fill:.3f} < 官方 min {ICON_FILL_MIN}）："
              f"这一张的头发/肩盖不住菱形的左右尖 ⇒ 格子里人物四周会透出选人页底色。"
              f"官方之所以张张铺满是因为 icon 带背景（我们的是抠图）。要铺满就 --head 人工把框收紧到头发里。")
    if not (ICON_CENTROID_BAND[0] <= r <= ICON_CENTROID_BAND[1]):
        print(f"  ⚠ WARN 细节重心 {r:.3f} 落在官方 p05~p95 之外（{ICON_CENTROID_BAND[0]}~{ICON_CENTROID_BAND[1]}）"
              f"⇒ 这张的构图和官方胸像不一样（脸偏上/偏下）")

    out = f"{a.outdir.rstrip('/')}/"
    preset = BIG_PRESETS[a.style]
    big, big_scale = compose(fig, BIG_CANVAS, preset["height"], preset["feet"], preset.get("dx", 0))
    report_placement(f"{a.cid}_big.png", np.asarray(big, float), BIG_CANVAS, preset["feet"],
                     preset.get("dx", 0))
    need = MAX_UPSCALE_SOURCE_HEIGHT[a.style]
    effective = big_scale * SELECT_DRAW_SCALE
    print(f"立绘真机等效放大 {effective:.2f} 倍（画布 {big_scale:.2f} × 屏 {SELECT_DRAW_SCALE}）"
          f"｜闸门 {BIG_MAX_EFFECTIVE_UPSCALE:.1f} 倍｜这档要源人物高 ≥{need}px（手头这源 {fig.size[1]}px）")
    if effective > BIG_MAX_EFFECTIVE_UPSCALE:
        print(f"  ⚠ WARN 分辨率不够：{fig.size[0]}×{fig.size[1]} 的人物被放大到真机 {effective:.2f} 倍"
              f"（风格档 {a.style}）⇒ 屏上会发虚（位置、大小都对，只是糊）。"
              f"退路两条：① 把这张图先做一次超分/高清重绘再喂进来（源到 ≥{need}px 高即可）；"
              f"② 换一张本来就大的原图。别靠调小落位遮丑 —— 那只会把「糊」换成「小」。")

    mp_scale = MP_HEIGHT / fig.size[1]
    if mp_scale > BIG_MAX_EFFECTIVE_UPSCALE:
        print(f"  ⚠ WARN 卡片头像同问题：_mp 把人物放大 {mp_scale:.2f} 倍凑 {MP_HEIGHT} 高"
              f"（卡片那一级的屏倍率还没在真机量过，所以这条只报画布倍率）")

    img.save(out + "cutout.png")
    mp.save(out + f"{a.cid}_mp.png")
    icon.save(out + f"{a.cid}_icon.png")
    big.save(out + f"{a.cid}_big.png")
    for name, im in ((f"{a.cid}_mp", mp), (f"{a.cid}_icon", icon), (f"{a.cid}_big", big)):
        bg = Image.new("RGBA", im.size, (26, 26, 34, 255))
        bg.alpha_composite(im)
        bg.convert("RGB").save(out + f"dark_{name}.png")
    print(f"写入 {out}: cutout.png {a.cid}_mp.png {a.cid}_icon.png {a.cid}_big.png dark_*.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
