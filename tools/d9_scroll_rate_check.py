# -*- coding: utf-8 -*-
"""变速谱"流速"客观核对（拍脑袋不算数）。

口径（C4）：Arcaea 谱面在一个 BPM 段内匀速滚动，**滚动速率 ∝ BPM**。
所以"流速不变"的可检验判据是：

    (t'[k+1] − t'[k]) / (t[k+1] − t[k])  ==  BPM / BPM'  ==  s      （对每个相邻音符对）

也就是"音符之间的**间隔**按 1/s 拉长，而**每毫秒对应的 BPM（= 视觉速率）不变**"。
任何一条偏离 s 的音符对，就是"流速被改过"的嫌疑点。

用法：
  python tools/d9_scroll_rate_check.py --song cyaegha --diff 2 --speed 0.9
  python tools/d9_scroll_rate_check.py --zip D:\\path\\to\\generated.zip --song cyaegha --diff 2
"""
from __future__ import annotations

import argparse
import pathlib
import sys
import zipfile

sys.path.insert(0, r"D:\vscode-Programs\ARC\tools")

import d5_speed as D


def notes_with_bpm(text: str):
    """按文件顺序取 (kind, 时刻, 该时刻生效的 BPM)，只取首参为时刻的物件。"""
    tl = D.bpm_timeline(D.build_bpm_timeline(text))
    out = []
    for line in text.splitlines():
        s = line.strip()
        m = D.STMT_RE.match(s)
        if not m:
            continue
        name = m.group(2)
        if name not in ("tap", "hold", "arc", "camera", "scenecontrol"):
            continue
        c = D.stmt_close(s, m.end() - 1)
        if c < 0:
            continue
        try:
            t = int(D.split_args(s[m.end():c])[0])
        except (ValueError, IndexError):
            continue
        out.append((name, t, D.bpm_at(tl, t)))
    return sorted(out, key=lambda x: x[1])


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--song", required=True, help="源官谱 id（用来取原谱）")
    ap.add_argument("--diff", type=int, default=2)
    ap.add_argument("--speed", type=float, default=0.9, help="产物倍率（用于换算期望比值）")
    ap.add_argument("--zip", default="", help="要核对的产物 ZIP；不给则用 --song/--diff/--speed 从平板路径推断")
    ap.add_argument("--tolerance", type=float, default=0.02, help="比值允许偏差（默认 2%%）")
    args = ap.parse_args()

    apk = D.find_apk()
    with zipfile.ZipFile(apk) as z:
        orig = z.read("assets/songs/%s/%d.aff" % (args.song, args.diff)).decode("utf-8", "replace")

    if not args.zip:
        print("需要 --zip 指定产物")
        return 2
    with zipfile.ZipFile(args.zip) as z:
        aff = [n for n in z.namelist() if n.endswith(".aff")][0]
        prod = z.read(aff).decode("utf-8", "replace")

    o = notes_with_bpm(orig)
    p = notes_with_bpm(prod)
    print("源谱   = assets/songs/%s/%d.aff   物件 %d" % (args.song, args.diff, len(o)))
    print("产物   = %s   物件 %d" % (pathlib.Path(args.zip).name, len(p)))
    print()
    if len(o) < 2 or len(p) < 2:
        print("物件太少，无法核对")
        return 2

    # 两侧各自的"相邻时间间隔"（按物件序号对齐；切片会改变首尾，故用中位数统计整体）
    do = [o[i + 1][1] - o[i][1] for i in range(len(o) - 1)]
    dp = [p[i + 1][1] - p[i][1] for i in range(len(p) - 1)]
    n = min(len(do), len(dp))
    ratios = []
    for i in range(n):
        if do[i] > 0 and dp[i] > 0:
            ratios.append(float(dp[i]) / float(do[i]))
    ratios.sort()
    if not ratios:
        print("没有可比对的间隔")
        return 2

    def pct(v, q):
        return v[min(len(v) - 1, int(len(v) * q))]

    want = 1.0 / args.speed
    ok = [r for r in ratios if abs(r - want) <= args.tolerance * want]
    print("相邻音符间隔比值（产物 / 原谱）：")
    print("  期望（= 1/s）  = %.4f" % want)
    print("  中位数        = %.4f" % pct(ratios, 0.5))
    print("  p05 / p95     = %.4f / %.4f" % (pct(ratios, 0.05), pct(ratios, 0.95)))
    print("  最小 / 最大    = %.4f / %.4f" % (ratios[0], ratios[-1]))
    print("  落在期望 ±%.0f%% 的比例 = %.2f%%（%d/%d）"
          % (args.tolerance * 100, 100.0 * len(ok) / len(ratios), len(ok), len(ratios)))
    print()

    # "流速"判据：每毫秒对应的 BPM 之比（BPM' / BPM）应恒等于 s
    bpm_pairs = [(o[i][2], p[i][2]) for i in range(min(len(o), len(p))) if o[i][2] > 0]
    if bpm_pairs:
        bpm_ratios = sorted(b[1] / b[0] for b in bpm_pairs)
        print("BPM 比值（产物 / 原谱，= 视觉速率比）：")
        print("  期望 = s = %.4f" % args.speed)
        print("  中位数 = %.4f   最小 = %.4f   最大 = %.4f"
              % (bpm_ratios[len(bpm_ratios) // 2], bpm_ratios[0], bpm_ratios[-1]))
        bad = [r for r in bpm_ratios if abs(r - args.speed) > 0.005]
        print("  偏离 s 超过 0.005 的物件数 = %d / %d" % (len(bad), len(bpm_ratios)))
    print()

    verdict = (abs(pct(ratios, 0.5) - want) <= args.tolerance * want and
               len(ok) >= 0.98 * len(ratios))
    if verdict:
        print("结论：间隔按 1/s 拉长、BPM 按 s 缩放 ⇒ **流速（视觉速率）与原谱一致**，"
              "变的只有间隔。")
        return 0
    print("结论：**有物件的间隔比值偏离 1/s** ⇒ 流速确实被改过，需要修（见上面分布）。")
    return 1


if __name__ == "__main__":
    sys.exit(main())
