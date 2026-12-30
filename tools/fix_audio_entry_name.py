# -*- coding: utf-8 -*-
"""把音频条目名统一成 base.ogg（内容可能是 PCM WAV —— 见注释说明）。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")

OLD = '            zos.putNextEntry(new ZipEntry(needWav ? "base.wav" : "base.ogg"));'
NEW = ('            // 变速后的音频是 PCM WAV，但**条目名仍写 base.ogg**：\n'
       '            // 引擎那条 FMOD 通路对 .ogg 之外的扩展名不友好（实测 base.wav 会抛\n'
       '            // AudioProvider_error）。FMOD 自身支持 WAV 且按内容识别，\n'
       '            // 用 .ogg 这个名字把 WAV 内容喂进去是最省的兼容做法。\n'
       '            zos.putNextEntry(new ZipEntry("base.ogg"));')


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    if OLD not in text:
        print("!! 未找到目标行")
        return 1
    PATH.write_text(text.replace(OLD, NEW), encoding="utf-8", newline="\n")
    print("已改为 base.ogg")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
