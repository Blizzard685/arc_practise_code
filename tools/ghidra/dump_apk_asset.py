#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""dump_apk_asset.py —— 从宿主 APK 里按名取出单个资产（不解压整包）。

背景（B2/D7.1）：官方 `songs/packlist` 定义了"曲包瓦片"的全部字段。我们自造的包条目
如果缺字段，引擎就不画瓦片 —— 所以需要拿到官方条目的真实形态做对照（C4：数值要有出处）。

用法:
  python dump_apk_asset.py songs/packlist                 # 打印 JSON（截断）
  python dump_apk_asset.py songs/packlist --out x.json    # 落盘
  python dump_apk_asset.py --list songs/                  # 列出匹配到的条目名
"""
import argparse
import json
import sys
import zipfile
from pathlib import Path

HOST_APK = Path(r"E:\arc-work\d1\host_v3_signed.apk")


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("name", nargs="?", help="资产名（支持后缀匹配，如 songs/packlist）")
    ap.add_argument("--apk", default=str(HOST_APK))
    ap.add_argument("--out", default=None, help="写到这个文件而不是打印")
    ap.add_argument("--list", action="store_true", help="只列出匹配的条目")
    ap.add_argument("--max", type=int, default=4000, help="打印时的最大字节数")
    args = ap.parse_args(argv)

    apk = Path(args.apk)
    if not apk.exists():
        print("找不到宿主 APK: %s（E: 盘可能没挂上，见交接文档 §1）" % apk, file=sys.stderr)
        return 2

    with zipfile.ZipFile(apk) as zf:
        names = [n for n in zf.namelist() if args.name and n.endswith(args.name)]
        if not names:
            print("APK 里没有匹配 %r 的条目" % args.name, file=sys.stderr)
            return 1
        if args.list:
            for n in names:
                print(n)
            return 0
        # 取最短的那个（通常就是要找的规范路径）
        target = min(names, key=len)
        data = zf.read(target)
        print("条目: %s  (%d 字节)" % (target, len(data)), file=sys.stderr)

    if args.out:
        Path(args.out).write_bytes(data)
        print("已写出: %s" % args.out, file=sys.stderr)
        return 0

    text = data.decode("utf-8", errors="replace")
    try:
        obj = json.loads(text)
        text = json.dumps(obj, ensure_ascii=False, indent=2)
    except Exception:
        pass
    print(text[: args.max])
    if len(text) > args.max:
        print("…（共 %d 字节，已截断）" % len(text))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
