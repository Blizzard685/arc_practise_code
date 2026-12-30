# -*- coding: utf-8 -*-
"""PracticeGenerator：变速音频改成"native 编码成真 OGG"。

之前写的是 PCM WAV（条目名 base.ogg）：FMOD 能打开但引擎随后按 Ogg 解析时空指针闪退。
现在调用 libarc_helper.so 里的 libvorbis 编码器；编码器不可用时**直接报错**，
不再写出会让游戏闪退的假 OGG（纪律 C3：失败要如实）。
"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")

OLD = """        final boolean needWav = Math.abs(speed - 1.0) > 1e-9 || t0 > 0;
        File wavFile = null;
        if (needWav) {
            wavFile = new File(tmpDir, "out.wav");
            AudioTools.renderToWav(srcOgg, t0, t1, speed, wavFile);
        }"""

NEW = """        // 需要重编码吗？原速且从头开始 ⇒ 直接沿用原 OGG（零失真、体积最小）。
        final boolean needReencode = Math.abs(speed - 1.0) > 1e-9 || t0 > 0;
        File oggFile = null;
        if (needReencode) {
            oggFile = new File(tmpDir, "out.ogg");
            if (!AudioTools.renderToOgg(srcOgg, t0, t1, speed, oggFile)) {
                // 宁可失败也不写出会让游戏闪退的假 OGG
                throw new IOException("OGG 编码器不可用（libarc_helper.so 版本过旧？），已取消生成");
            }
        }"""


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    if OLD not in text:
        print("!! 未找到渲染块，未改动")
        return 1
    text = text.replace(OLD, NEW, 1)

    # ZIP 写入部分：base.ogg 内容改成真 OGG 文件
    old_zip = """            if (needWav) {
                byte[] buf = new byte[1 << 16];
                try (java.io.FileInputStream in = new java.io.FileInputStream(wavFile)) {
                    int n;
                    while ((n = in.read(buf)) > 0) zos.write(buf, 0, n);
                }
            } else {
                zos.write(AudioTools.readAsset(ctx, oggAsset));
            }"""
    new_zip = """            if (needReencode) {
                byte[] buf = new byte[1 << 16];
                try (java.io.FileInputStream in = new java.io.FileInputStream(oggFile)) {
                    int n;
                    while ((n = in.read(buf)) > 0) zos.write(buf, 0, n);
                }
            } else {
                zos.write(AudioTools.readAsset(ctx, oggAsset));
            }"""
    if old_zip in text:
        text = text.replace(old_zip, new_zip, 1)
        print("ZIP 写入段已更新")
    else:
        print("!! ZIP 写入段未匹配（可能是 needWav 变量名不同）")

    PATH.write_text(text, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
