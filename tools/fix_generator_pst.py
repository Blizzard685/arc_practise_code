# -*- coding: utf-8 -*-
"""收尾改动：删掉旧的 wavFile 块、加 sourceRating()、改 songlistJson 签名。"""
from __future__ import annotations

import pathlib

PATH = pathlib.Path(
    r"D:\vscode-Programs\ARC\ui\java\com\arcpractice\PracticeGenerator.java")

# 1) 删掉残留的旧 wavFile 块（第 566..570 行，1-based）
DROP_FROM, DROP_TO = 566, 570

SOURCE_RATING = '''    /** 源难度的定数（rating）；找不到返回 0。生成物一律写 PST 槽位但定数照搬源难度。 */
    public static int sourceRating(Context ctx, String songId, int slot) {
        try {
            byte[] raw = AudioTools.readAsset(ctx, "songs/songlist");
            JSONObject obj = new JSONObject(new String(raw, "UTF-8"));
            JSONArray songs = obj.getJSONArray("songs");
            for (int i = 0; i < songs.length(); i++) {
                JSONObject s = songs.getJSONObject(i);
                if (!songId.equals(s.optString("id"))) continue;
                JSONArray diffs = s.optJSONArray("difficulties");
                if (diffs == null) return 0;
                for (int k = 0; k < diffs.length(); k++) {
                    JSONObject d = diffs.getJSONObject(k);
                    if (d.optInt("ratingClass", -1) == slot) {
                        return d.optInt("rating", 0);
                    }
                }
            }
        } catch (Exception ignored) {
        }
        return 0;
    }

    // ------------------------------------------------------------ 入口
'''.split("\n")

OLD_SIG = "    private static String songlistJson(String pkg, String title, Context ctx, String songId,\n                                       int slot) {"
NEW_SIG = "    private static String songlistJson(String pkg, String title, int slot, int rating) {"


def main() -> int:
    lines = PATH.read_text(encoding="utf-8").split("\n")

    # 1) 删旧块
    print("删除 %d..%d 行：" % (DROP_FROM, DROP_TO))
    for i in range(DROP_FROM - 1, DROP_TO):
        print("   %s" % lines[i].strip()[:70])
    del lines[DROP_FROM - 1:DROP_TO]

    # 2) 在 "// ---- 入口" 之前插入 sourceRating
    for i, l in enumerate(lines):
        if l.strip() == "// ------------------------------------------------------------ 入口":
            lines[i:i] = SOURCE_RATING
            print("已在第 %d 行前插入 sourceRating()" % (i + 1))
            break

    text = "\n".join(lines)

    # 3) 改 songlistJson 签名
    if OLD_SIG in text:
        text = text.replace(OLD_SIG, NEW_SIG)
        print("songlistJson 签名已更新")
    else:
        print("!! 未找到 songlistJson 原签名")

    # 4) rating 用传进来的值，ratingPlus 跟随
    text = text.replace('            d.put("rating", 9);',
                        '            d.put("rating", rating > 0 ? rating : 1);')
    PATH.write_text(text, encoding="utf-8", newline="\n")
    print("写出完成，共 %d 行" % len(text.split("\n")))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
