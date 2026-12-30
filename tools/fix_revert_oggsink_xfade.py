# -*- coding: utf-8 -*-
"""把 AudioTools.java 里 OggSink 整类替换成"不做接缝处理"的干净版本。

背景：我试过在 OggSink 里做循环接缝交叉淡化，离线逐帧验证（tools/XfadeVerify.java）
证明它数学上不成立 —— 把末样本"挪到开头"，落差只是从尾部邻域转移到开头邻域。
唯一物理正确的做法是把切割点移到波形相位对齐处（PC 侧已实现），但那会改变段长，
需要需求方拍板。所以这里回退，只留注释说明"试过并撤掉了"。

用 Python 改写（不用 PowerShell），避免 GBK 往返吃掉换行/造成乱码（D5D6-实测记录.md §8.2）。
"""
from __future__ import annotations

import io
import pathlib
import sys

PATH = pathlib.Path(r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\AudioTools.java")

NEW_CLASS = '''    /**
     * 按 OGG_BLOCK_FRAMES 攒块写进编码器，并把总帧数锁在 limitFrames（多截少补）。
     *
     * ⚠️ D6 无缝循环的"交叉淡化"在这里**试过并撤掉了**（留证，别再走一遍）：
     * 想法是"末尾 64 帧与开头 64 帧交叉淡化，并让末样本 == 首样本"。
     * 离线逐帧验证脚本 `tools/XfadeVerify.java` 证明它**数学上不成立**：
     * `w=k/(n−1)` 确实让末样本等于**首样本**，但回卷落差随即变成
     * `|首样本 − 首样本自身邻域|`，实测又回到几千（原始量化单位），
     * 而原本的落差只是 `|首样本 − 末样本|` —— 落差没有消失，只是从
     * "尾部邻域"转移到了"开头邻域"。
     *
     * 唯一物理上正确的做法是**把切割点移到波形相位对齐处**
     * （PC 侧 `tools/d6_loop_probe.py::find_aligned_cut` 已实现：
     * 落差 0.52858 → 0.00049），但它会改变段长 ⇒ 需需求方拍板
     * （三方案见 `计划A-无需反汇编.md` A7）。
     * 所以本类**不做**任何接缝处理：输出与输入逐样本一致。
     */
    private static final class OggSink {
        private final int handle;
        private final int channels;
        private final int frameLimit;
        private final short[] block;
        private int blockFrames = 0;
        private long written = 0;
        private boolean failed = false;

        OggSink(int handle, int channels, long limitFrames) {
            this.handle = handle;
            this.channels = channels;
            this.frameLimit = (int) Math.min(Integer.MAX_VALUE, Math.max(0, limitFrames));
            this.block = new short[OGG_BLOCK_FRAMES * channels];
        }

        boolean push(short[] samples, int frames) {
            int off = 0;
            while (off < frames && !failed) {
                final int room = Math.min(Math.min(block.length / channels - blockFrames,
                        frames - off), frameLimit - (int) written);
                if (room <= 0) break;
                System.arraycopy(samples, off * channels, block, blockFrames * channels,
                        room * channels);
                blockFrames += room;
                off += room;
                written += room;
                if (blockFrames == block.length / channels && !flushBlock()) return false;
            }
            return !failed;
        }

        private boolean flushBlock() {
            if (blockFrames == 0) return true;
            final boolean ok = nativeOggWrite(handle, block, blockFrames);
            if (!ok) failed = true;
            blockFrames = 0;
            return ok;
        }

        /** 收尾：不足 expectedFrames 就补静音（并记日志），够了就正常冲块。 */
        boolean finish(long expectedFrames) {
            if (written < expectedFrames) {
                final long deficit = expectedFrames - written;
                Log.w(LOG_TAG, "变速输出比目标少 " + deficit + " 帧（" + (deficit * 1000L / 44100)
                        + " ms），末尾补静音");
                final short[] zeros = new short[Math.min(65536, (int) Math.min(deficit,
                        Integer.MAX_VALUE)) * channels];
                long left = deficit;
                while (left > 0 && !failed) {
                    final int n = (int) Math.min(left, zeros.length / channels);
                    if (!push(zeros, n)) break;
                    left -= n;
                }
            }
            return flushBlock() && !failed;
        }

        long written() {
            return written;
        }
    }
'''


def main() -> int:
    text = PATH.read_text(encoding="utf-8")
    start_marker = "    /** 按 OGG_BLOCK_FRAMES 攒块写进编码器，并把总帧数锁在 limitFrames（多截少补）。 */\n    private static final class OggSink {"
    alt_marker = "    /**\n     * 按 OGG_BLOCK_FRAMES 攒块写进编码器"
    i = text.find(start_marker)
    if i < 0:
        i = text.find(alt_marker)
    if i < 0:
        print("找不到 OggSink 起始标记")
        return 1

    # 从起始位置往后找类的结尾：第一个 "\n    }\n"（缩进 4 空格的右括号）
    end_marker = "\n    }\n"
    j = text.find(end_marker, i)
    if j < 0:
        print("找不到 OggSink 结尾")
        return 1
    j += len(end_marker)

    old = text[i:j]
    print("替换区间 = 字符 %d..%d（%d 字符）" % (i, j, len(old)))
    print("旧内容首行:", old.splitlines()[0])
    print("旧内容末行:", old.rstrip().splitlines()[-1])

    new_text = text[:i] + NEW_CLASS + text[j:]
    PATH.write_text(new_text, encoding="utf-8", newline="\n")
    print("已写出（UTF-8 无 BOM，LF）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
