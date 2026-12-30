# -*- coding: utf-8 -*-
"""把 PracticeGenerator 里"音频渲染"那段换成新的分窗流式实现。

那段代码在 GBK 往返里被破坏过（注释乱码 + 换行被吃），逐行匹配已不可靠，
所以按行号整体替换，并把同一段里的乱码中文一并写回正确文字。
"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")

# 0-based 区间：第 543 行的注释 ~ 第 554 行（含）
START = 542
END = 555

NEW = '''        // ---- 音频：切片后必须裁；变速后必须重编码（Vorbis 无编码器 → WAV）。
        // 分窗解码 + 流式写 WAV，峰值内存与曲长无关
        // （早先整体解码、再开等长 float[] 做重叠相加，实测直接 OutOfMemoryError）。
        File tmpDir = new File(ctx.getCacheDir(), "practice");
        if (!tmpDir.isDirectory() && !tmpDir.mkdirs()) throw new IOException("无法创建临时目录");
        String oggAsset = "songs/" + songId + "/base.ogg";
        File srcOgg = AudioTools.copyAsset(ctx, oggAsset, tmpDir, "src.ogg");
        final boolean needWav = Math.abs(speed - 1.0) > 1e-9 || t0 > 0;
        File wavFile = null;
        if (needWav) {
            wavFile = new File(tmpDir, "out.wav");
            AudioTools.renderToWav(srcOgg, t0, t1, speed, wavFile);
        }'''.split("\n")


def main() -> int:
    lines = PATH.read_text(encoding="utf-8").split("\n")
    print("替换前 %d..%d 行：" % (START + 1, END))
    for i in range(START, END):
        print("   %s" % lines[i][:70])
    out = lines[:START] + NEW + lines[END:]
    PATH.write_text("\n".join(out), encoding="utf-8", newline="\n")
    print("替换为 %d 行" % len(NEW))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
