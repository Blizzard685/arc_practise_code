#!/usr/bin/env python3
"""名册合并的 PC 侧复算（C4：每个交出去的数字都要能重算）。

本轮没有真机，`CustomPartners::MergeRoster` 只能这样验：把生成物里那份**同一条记录**
（从 `src/data/CustomPartnerRoster.inc` 抠 `R"json(...)json"`，不复制第二份；生成器与
manifest 见 `tools/gen_custom_partners.py` / `configs/custom_partners.json`）按同一套规则
并到官方 `char/characters.json` 尾部，再检查

  1. 合并结果能被 JSON 解析、是数组；
  2. 条数 = 官方条数 + 追加条数，且我们的 id 真的在里面；
  3. **等长交付**：合并结果和官方一样多字节 —— 引擎全库只有一个 `AAsset_read`
     调用点，它按申报长度分配、"读到 < 申报"就判整份资产失败（round-23 真机实测
     的崩溃链起点，见 evidence/round23/报告.md §6）；
  4. 腾出来的字节只来自**字符串字面量以外**的排版空白，官方 99 条逐条比对内容不变；
  5. 两个 token 之间只隔空白的段落保留 1 字节，不会把 `123 456` 粘成 `123456`。

用法：
    python tools/check_roster_merge.py --apk <path-to-built-apk>
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys

REPO = pathlib.Path(__file__).resolve().parents[1]
SOURCE = REPO / "vendor/ArcHelperModule/src/data/CustomPartnerRoster.inc"
ROSTER_ENTRY = "assets/char/characters.json"

SPACES = frozenset(b" \r\n\t")
QUOTE = ord('"')
BACKSLASH = ord("\\")
# 与 C++ 的 MightGlue 同一套：这两个字符之间只隔空白时，删空整段会把它们粘成一个 token。
GLUEABLE = frozenset(
    bytes([QUOTE, ord("-"), ord("."), ord("+")])
    + bytes(range(ord("0"), ord("9") + 1))
    + bytes(range(ord("A"), ord("Z") + 1))
    + bytes(range(ord("a"), ord("z") + 1))
)


def embedded_records() -> list[dict]:
    text = SOURCE.read_text(encoding="utf-8")
    match = re.search(r'R"json\((.*?)\)json"', text, re.S)
    if not match:
        raise SystemExit(f'{SOURCE.name} 里找不到 R"json(...)json" 记录块')
    records = json.loads(match.group(1))
    if not isinstance(records, list):
        raise SystemExit("内嵌记录必须是数组")
    return records


def official_roster(apk: pathlib.Path) -> bytes:
    raw = subprocess.run(
        ["unzip", "-p", str(apk), ROSTER_ENTRY], capture_output=True, check=True
    ).stdout
    if not isinstance(json.loads(raw), list):
        raise SystemExit("官方名册不是数组，脚本的插入规则不适用")
    return raw


def might_glue(text: bytes, start: int, end: int) -> bool:
    if start == 0 or end >= len(text):
        return False
    return text[start - 1] in GLUEABLE and text[end] in GLUEABLE


def reclaim_whitespace(text: bytearray, wanted: int) -> int:
    """与 C++ 的 ReclaimWhitespace 同规则：只删字符串外的空白，从后往前删。

    返回实际腾出的字节数（删不够就返回能删的上限，由调用方判失败）。
    """
    if wanted == 0:
        return 0
    runs: list[tuple[int, int, bool]] = []
    in_string = False
    escaped = False
    i = 0
    while i < len(text):
        c = text[i]
        if in_string:
            if escaped:
                escaped = False
            elif c == BACKSLASH:
                escaped = True
            elif c == QUOTE:
                in_string = False
            i += 1
            continue
        if c == QUOTE:
            in_string = True
            i += 1
            continue
        if c not in SPACES:
            i += 1
            continue
        start = i
        while i < len(text) and text[i] in SPACES:
            i += 1
        runs.append((start, i - start, might_glue(text, start, i)))

    freed = 0
    for start, length, glue in reversed(runs):
        if freed >= wanted:
            break
        usable = length - 1 if glue else length
        if usable == 0:
            continue
        take = min(usable, wanted - freed)
        del text[start : start + take]
        freed += take
    return freed


def merge(official: bytes, records: list[dict], existing_ids: set[int]):
    """与 C++ 同规则：尾巴前插记录，再从尾巴之前的字符串外空白里腾出同样多的字节。

    全程按**字节**算：名册里有中日韩文，字符下标和字节下标不是一回事。
    """
    close = official.rfind(b"]")
    if close < 0:
        raise SystemExit("官方名册结尾没有 ]")
    insert_at = close
    while insert_at > 0 and official[insert_at - 1] in SPACES:
        insert_at -= 1

    addition = b""
    appended = 0
    for record in records:
        character_id = record["character_id"]
        if character_id in existing_ids:
            print(f"  跳过 id {character_id}（官方已有，让位）")
            continue
        comma = b"" if appended == 0 and official[insert_at - 1 : insert_at] == b"[" else b","
        addition += comma + b"\n" + json.dumps(
            record, ensure_ascii=False, separators=(",", ":")
        ).encode("utf-8")
        appended += 1
    if appended == 0:
        return official, 0, insert_at, 0

    prefix = bytearray(official[:insert_at])
    freed = reclaim_whitespace(prefix, len(addition))
    if freed != len(addition):
        return official, 0, insert_at, freed
    return bytes(prefix) + addition + official[insert_at:], appended, insert_at, freed


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--apk", default="D:/arc-work/ui/arc_v2base_a8e056e8.apk")
    parser.add_argument("--skill-id", default=None,
                        help="复算时把所有记录的技能 id 强制换成这一串（试配置用的）；"
                             "不填就按每条记录自带的 skill_id 复算")
    args = parser.parse_args()

    apk = pathlib.Path(args.apk)
    if not apk.exists():
        raise SystemExit(f"找不到 APK：{apk}")

    official = official_roster(apk)
    official_json = json.loads(official)
    existing = {record["character_id"] for record in official_json}
    records = embedded_records()
    # 默认**不覆盖**：交付的是生成物里那 8 条各自带的 skill_id（5 条是空串，是档案里的设计），
    # 以前无条件写 args.skill_id（默认空串）会把官方那几条也掏空 ⇒ 校验的是一份根本不会
    # 交付的名册，PASS 说的是另一件事。要看配置覆盖后的形状就显式传 --skill-id。
    if args.skill_id is not None:
        for record in records:
            record["skill_id"] = args.skill_id
    else:
        args.skill_id = "(每条自带)"

    merged, appended, insert_at, freed = merge(official, records, existing)
    if appended == 0:
        print("FAIL：一条都没并进去（id 撞官方 / 空白腾不出来）")
        return 1
    merged_json = json.loads(merged)
    ids = [record["character_id"] for record in merged_json]

    print(f"官方名册：{len(official_json)} 条、{len(official)} 字节（{apk.name}）")
    print(f"追加：{appended} 条 ⇒ 合并后 {len(merged_json)} 条、{len(merged)} 字节"
          f"（腾出 {freed} 字节分隔空白）")
    if merged_json:
        last = merged_json[-1]
        print(f"  id 尾部序列：{ids[-3:]}；最后一条 name={last.get('name')!r} "
              f"skill_id={last.get('skill_id')!r}")

    problems = []
    if len(merged) != len(official):
        problems.append(f"不是等长交付：合并 {len(merged)} ≠ 官方 {len(official)}")
    if len(merged_json) != len(official_json) + appended:
        problems.append("条数对不上")
    if len(set(ids)) != len(ids):
        problems.append("出现重复 character_id")
    if any("character_id" not in record for record in merged_json):
        problems.append("有条记录丢了 character_id")
    for index, record in enumerate(official_json):
        if merged_json[index] != record:
            problems.append(f"官方第 {index} 条（id {record.get('character_id')}）内容被改动")
            break
    for record in records:
        if record["character_id"] not in ids:
            problems.append(f"我们的 id {record['character_id']} 没进合并结果")

    if problems:
        print("FAIL：" + "；".join(problems))
        return 1
    print(f"PASS：等长交付（{len(merged)} 字节）、官方 {len(official_json)} 条逐条一致、"
          f"只在尾巴前多了 {appended} 条")
    return 0


if __name__ == "__main__":
    sys.exit(main())
