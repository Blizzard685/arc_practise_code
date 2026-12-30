# -*- coding: utf-8 -*-
r"""练习谱"出厂自检"：对**将要打进 zip 的三样东西**（.aff / base.ogg / songlist.json）做体检。

来源：GPT 评审建议的静态检查清单（2026-10-09）+ 我们自己的已确认崩溃机制。
目标：在任何真机测试之前，把"结构上一定会崩"和"结构可疑"的包挑出来。

用法：
    python tools/validate_practice_zip.py <zip 或 目录> [...]
    python tools/validate_practice_zip.py --json <zip>
    python tools/validate_practice_zip.py --all-local

检查项（SEV：FATAL=已确认会崩；HIGH=很可能；WARN=可疑；INFO=提示）
  Ogg  : serial 数 > 1（已确认必崩）、页链断裂、无 EOS、末页 granule 时长、
         以及"最后一个物件 > 音频时长 + 300ms"（可疑）
  AFF  : 头段没以 `-` 结束、零长度 hold/arc、end < start、arctap 落在弧区间外、
         空的 `[...]`、t=0 处多个 timing、最早 timing 不在 0、负时间戳、
         timinggroup 花括号不平衡
  JSON : 解析失败、id 与包名不一致、bpm/bpm_base 类型、缺 difficulties、
         ratingClass 与包内 .aff 文件名不一致
"""
from __future__ import annotations

import argparse
import collections
import glob
import json
import os
import re
import struct
import sys
import zipfile

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

FATAL, HIGH, WARN, INFO = "FATAL", "HIGH", "WARN", "INFO"
SEV_ORDER = {FATAL: 0, HIGH: 1, WARN: 2, INFO: 3}
SEV_NAME = {v: k for k, v in SEV_ORDER.items()}

STMT = re.compile(r"^\s*(\w+)\s*\(")
BARE = re.compile(r"^\s*\(")
ARCTAP = re.compile(r"arctap\s*\(\s*(-?\d+)\s*\)")
NAME_RE = re.compile(r"^(?P<src>.+?)_(?P<diff>PST|PRS|FTR|BYD|ETR)_(?P<mode>[tn])_"
                     r"(?P<a>\d+)-(?P<b>\d+)_(?P<sp>\d+)\.zip$")


def scan_ogg(data: bytes):
    """页头扫描：serial 计数、页数、按页长能否走通、EOS、末页 granule。"""
    offs, serials = [], collections.Counter()
    i = 0
    while True:
        j = data.find(b"OggS", i)
        if j < 0:
            break
        offs.append(j)
        if j + 27 <= len(data):
            serials[struct.unpack_from("<I", data, j + 14)[0]] += 1
        i = j + 4
    walk_ok, off, walked = True, 0, 0
    while off + 27 <= len(data):
        if data[off:off + 4] != b"OggS":
            walk_ok = False
            break
        seg = data[off + 26]
        if off + 27 + seg > len(data):
            walk_ok = False
            break
        off += 27 + seg + sum(data[off + 27:off + 27 + seg])
        walked += 1
    eos, last_granule = False, 0
    if offs:
        j = offs[-1]
        if j + 27 <= len(data):
            eos = bool(data[j + 5] & 0x04)
            last_granule = struct.unpack_from("<q", data, j + 6)[0]
    return dict(serials=serials, pages=len(offs),
                walk_ok=walk_ok and off >= len(data) - 1, walked=walked,
                eos=eos, last_granule=last_granule, size=len(data))


def ogg_checks(data: bytes, findings: list):
    s = scan_ogg(data)
    if len(s["serials"]) > 1:
        findings.append((FATAL, "Ogg 有 %d 个 serial（%s）⇒ 编码会话交错，本项已确认必崩"
                         % (len(s["serials"]),
                            " ".join("%08x×%d" % (k, v) for k, v in s["serials"].items()))))
    if not s["walk_ok"]:
        findings.append((FATAL, "Ogg 页链断裂（按页长只走通 %d/%d 页）" % (s["walked"], s["pages"])))
    if not s["eos"]:
        findings.append((HIGH, "Ogg 最后一页没有 EOS 标志"))
    return s, (s["last_granule"] / 44100.0 if s["last_granule"] > 0 else 0.0)


def split_args(text: str):
    out, depth, cur = [], 0, []
    for ch in text:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            out.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    out.append("".join(cur))
    return [a.strip() for a in out]


def stmt_close(s: str, open_idx: int):
    depth = 0
    for i in range(open_idx, len(s)):
        if s[i] == "(":
            depth += 1
        elif s[i] == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def aff_checks(text: str, findings: list):
    lines = text.split("\n")
    header, header_seen, depth = True, False, 0
    timing_at_zero, earliest_timing = [], None
    last_obj = zeros = empties = negs = 0
    for idx, raw in enumerate(lines):
        s = raw.strip()
        if header:
            if s == "-":
                header, header_seen = False, True
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("timinggroup"):
            depth += 1
            continue
        if s in ("};", "}"):
            depth -= 1
            if depth < 0:
                findings.append((FATAL, "第 %d 行有多余的 `}`（timinggroup 不平衡）" % (idx + 1)))
                depth = 0
            continue
        m = STMT.match(s)
        if m:
            name = m.group(1)
            close = stmt_close(s, m.end() - 1)
            if close < 0:
                findings.append((HIGH, "第 %d 行括号不闭合：%s" % (idx + 1, s[:60])))
                continue
            args = split_args(s[m.end():close])
            tail = s[close + 1:]
            if name == "timing" and len(args) >= 2:
                try:
                    t = int(args[0])
                except ValueError:
                    continue
                # ⚠️ 只统计**全局** timing：`timinggroup` 里每个组都有自己的 timing(0,…)，
                #    官方谱面（如 testify BYD）就有 4 个组级 timing(0,178,4.00) —— 那不是歧义。
                if depth == 0:
                    if t == 0:
                        timing_at_zero.append(args[1])
                    if earliest_timing is None or t < earliest_timing:
                        earliest_timing = t
                    if t < 0:
                        negs += 1
            elif name in ("hold", "arc") and len(args) >= 2:
                try:
                    a, b = int(args[0]), int(args[1])
                except ValueError:
                    continue
                last_obj = max(last_obj, b)
                if b < a:
                    findings.append((FATAL, "第 %d 行 %s 的 end < start（%d < %d）"
                                     % (idx + 1, name, b, a)))
                elif b == a:
                    zeros += 1
                if "[" in tail and "]" in tail:
                    seg = tail[tail.index("[") + 1:tail.rindex("]")]
                    if not seg.strip():
                        empties += 1
                    for mm in ARCTAP.finditer(seg):
                        t = int(mm.group(1))
                        if t < a or t > b:
                            findings.append((HIGH, "第 %d 行的 arctap(%d) 落在弧区间 [%d,%d] 之外"
                                             % (idx + 1, t, a, b)))
            continue
        if BARE.match(s):
            nums = re.findall(r"-?\d+", s.split(")")[0])
            if nums:
                t = int(nums[0])
                last_obj = max(last_obj, t)
                if t < 0:
                    negs += 1
    if not header_seen:
        findings.append((FATAL, "头段没有以 `-` 结束"))
    if depth != 0:
        findings.append((FATAL, "timinggroup 花括号不平衡（多 %d 个 `{`）" % depth))
    if len(timing_at_zero) > 1:
        findings.append((HIGH, "t=0 处有 %d 个 timing（%s）⇒ 有效 BPM 有歧义"
                         % (len(timing_at_zero), ", ".join(timing_at_zero[:4]))))
    if earliest_timing is None:
        findings.append((HIGH, "全谱没有任何 timing 事件"))
    elif earliest_timing > 0:
        findings.append((HIGH, "最早的 timing 在 %d ms（t=0 处没有 BPM）" % earliest_timing))
    if zeros:
        findings.append((HIGH, "有 %d 个零长度 hold/arc（`end == start`）" % zeros))
    if empties:
        findings.append((WARN, "有 %d 个空的 arctap 列表 `[]`" % empties))
    if negs:
        findings.append((WARN, "有 %d 个负时间戳" % negs))
    return dict(last_obj=last_obj, timing_at_zero=len(timing_at_zero),
                zeros=zeros, empties=empties)


def json_checks(raw: bytes, pkg_name: str, aff_names, findings: list):
    try:
        d = json.loads(raw.decode("utf-8"))
    except Exception as e:
        findings.append((FATAL, "songlist.json 解析失败：%s" % e))
        return {}
    songs = d.get("songs") if isinstance(d, dict) else None
    if not isinstance(songs, list) or not songs:
        findings.append((FATAL, "songlist.json 里没有 songs 数组"))
        return {}
    s = songs[0]
    if s.get("id") != pkg_name:
        findings.append((HIGH, "id(%s) 与包名(%s) 不一致" % (s.get("id"), pkg_name)))
    for field in ("bpm", "bpm_base"):
        if field not in s:
            findings.append((HIGH, "缺字段 %s" % field))
    if not isinstance(s.get("bpm"), str):
        findings.append((WARN, "`bpm` 不是字符串（官方是字符串，可能是引擎显示字段）"))
    bb = s.get("bpm_base")
    if not isinstance(bb, (int, float)) or isinstance(bb, bool):
        findings.append((HIGH, "`bpm_base` 不是数字：%r" % (bb,)))
    elif not bb > 0:
        findings.append((HIGH, "`bpm_base` 不是正数：%r" % (bb,)))
    diffs = s.get("difficulties")
    if not isinstance(diffs, list) or not diffs:
        findings.append((HIGH, "缺 difficulties"))
    else:
        slots = {str(x.get("ratingClass")) for x in diffs if isinstance(x, dict)}
        aff_slots = {n.split(".")[0] for n in aff_names if n.endswith(".aff")}
        if not slots & aff_slots:
            findings.append((HIGH, "difficulties 的 ratingClass(%s) 与包内 .aff(%s) 对不上"
                             % (sorted(slots), sorted(aff_slots))))
    for field in ("purchase", "version", "date"):
        if field not in s:
            findings.append((INFO, "官方 schema 有 `%s`，我们没写（历史一致，仅提示）" % field))
    return s


def check_zip(path: str):
    findings, info = [], {}
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        base = os.path.basename(path)
        pkg = base[:-4]
        affs = [n for n in names if n.endswith(".aff")]
        oggs = [n for n in names if n.endswith(".ogg")]
        if not affs:
            findings.append((FATAL, "包里没有 .aff"))
        if not oggs:
            findings.append((FATAL, "包里没有 .ogg"))
        if "songlist.json" not in names:
            findings.append((FATAL, "包里没有 songlist.json"))
        if oggs:
            s, dur = ogg_checks(z.read(oggs[0]), findings)
            info["ogg_duration_s"] = dur
            info["ogg"] = s
        if "songlist.json" in names:
            json_checks(z.read("songlist.json"), pkg, affs, findings)
        if affs:
            a = aff_checks(z.read(affs[0]).decode("utf-8", "replace"), findings)
            info.update(a)
            dur_ms = info.get("ogg_duration_s", 0.0) * 1000.0
            if dur_ms and a["last_obj"] > dur_ms + 300:
                findings.append((HIGH, "最后一个物件 %.0f ms 比音频时长 %.0f ms 晚 %.0f ms"
                                 "（官方演出谱会这样，但我们的产物这样写 ⇒ 可疑崩溃源，见 2026-10-09 的夹紧修法）"
                                 % (a["last_obj"], dur_ms, a["last_obj"] - dur_ms)))
        if not NAME_RE.match(base):
            findings.append((INFO, "包名不符合生成物 id 形态（模块会归到别的包）"))
    findings.sort(key=lambda f: SEV_ORDER[f[0]])
    return dict(path=path, info=info, findings=findings)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="*")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--all-local", action="store_true")
    args = ap.parse_args()

    targets = list(args.paths)
    if args.all_local:
        root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        for pat in ("evidence/b3-round4/*.zip", "evidence/research-consistency/practice/*.zip",
                    "evidence/research-speed/*.zip", ".tmp/scroll-test/*.zip"):
            targets += glob.glob(os.path.join(root, pat))
    files = []
    for t in targets:
        if os.path.isdir(t):
            files += sorted(glob.glob(os.path.join(t, "*.zip")))
        else:
            files.append(t)

    reports = [check_zip(f) for f in files]
    if args.json:
        print(json.dumps(reports, ensure_ascii=False, indent=1))
        return 0

    worst = 99
    for r in reports:
        print("== %-46s %s" % (os.path.basename(r["path"])[:46],
                               r["findings"][0][0] if r["findings"] else "-"))
        for sev, msg in r["findings"]:
            print("   [%-5s] %s" % (sev, msg))
            worst = min(worst, SEV_ORDER[sev])
        if not r["findings"]:
            print("   [ OK   ] 未发现结构问题")
    print("\n共 %d 个包；最高严重度：%s" % (len(reports), SEV_NAME.get(worst, "OK")))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
