# -*- coding: utf-8 -*-
# ⚠️ 第一行**必须**是上面那行 PEP 263 编码声明，不许删！
#    Ghidra 10.4 用 **Jython 2.7**（Python 2），而 Python 2 默认按 **ASCII** 读脚本；
#    本文件带中文注释 ⇒ 缺这行会直接报
#    `SyntaxError: Non-ASCII character in file ... but no encoding declared`
#    并且**整个导出都不执行**（Ghidra 日志里却只写 `Post-analysis succeeded`，
#    真报错在 stderr）—— 本轮就是这样白跑过一次 45 分钟的分析。
#    注意：声明只在文件**第 1 或第 2 行**才生效，所以它必须在最前面。
#
# Ghidra 无头脚本（Jython 2.7）—— **一次跑完**的反编译导出
#
# 目的：把"以后可能要用到的反编译材料"一次性导出，避免反复重跑 Ghidra（每次重跑要
#       重新分析 29 MB 的 libcocos2dcpp.so，很费时间）。
#
# 导出内容（全部写到 $RE_OUT，默认 E:\arc-work\re\out）：
#   functions.csv          全量函数清单：地址、名字、大小、签名
#   symbols.csv            全量符号（含 _ZTI/_ZTV 类型与虚表名，能还原 C++ 类名）
#   calls.csv              全量调用边：caller -> callee（不用重跑就能查调用链）
#   strings_xrefs.csv      全量字符串 + 引用它的函数（查 songlist/packlist 等入口）
#   decomp/<addr>_<name>.c 关键函数（关键词命中 + 其调用者/被调用者各一层）的反编译 C
#   summary.txt            本次导出的统计（函数数、命中数、耗时）
#
# 用法见 tools\ghidra\反编译一次跑完.md
#@category arcaea
#@runtime Jython

import os
import re
import time

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

# ---------------------------------------------------------------- 配置
OUT_ROOT = os.environ.get("RE_OUT", r"E:\arc-work\re\out")
DECOMP_DIR = os.path.join(OUT_ROOT, "decomp")
# 反编译命中上限（防止意外跑飞；正常应该只命中几千个）
MAX_DECOMPILE = int(os.environ.get("RE_MAX_DECOMPILE", "20000"))

# 关键词（**故意放宽**：宁可多导，也不要因为漏词而重跑一遍）
KEYWORDS = [
    # 曲库 / 曲包 / 歌单（本轮最关心的：热重载、曲包瓦片）
    "songlist", "Songlist", "SongList", "song_list", "packlist", "PackList", "pack_list",
    "PackListLayer", "PackChoiceLayer", "ExtendPackChoiceLayer", "PackListDelegate",
    "AddCell", "AppendCell", "CellState", "sidebar", "Sidebar", "initSidebar",
    "pack_parent", "PackUnlock", "isPackUnlocked", "SongUnlock", "unlockMask",
    "WorldExtend", "WorldMap", "worldExtend", "songlist.json", "songs/songlist",
    "MergeSonglist", "LoadSonglist", "ParseSonglist", "ReloadSonglist", "RefreshSonglist",
    # 歌曲 / 难度 / 选曲界面
    "Song", "Difficulty", "DifficultyClass", "ratingClass", "SongListLayer",
    "SelectSong", "MusicSelect", "SongSelect", "Jacket", "jacket",
    # 暂停菜单 / 对话框 / 按钮 / 面板（运行时练习模式要用）
    "Pause", "DialogLayer", "Dialog", "Button", "Toggle", "MenuLayer", "SettingLayer",
    "ui::Button", "TextButton", "Slider", "Popup", "Confirm",
    # 局内 / 判定 / 时间轴（运行时改倍率要用）
    "Gameplay", "LogicNote", "LogicArcNote", "ScoreState", "Judge", "Judgement",
    "Timeline", "Timer", "AudioProvider", "loadBGM", "SetSpeed", "PlaybackRate",
    # 红蓝谱落地要用的贴图/精灵
    "NoteSprite", "NoteTexture", "Sprite", "Texture2D", "setTexture", "SpriteFrame",
    # 资产层（我们 hook 的地方，便于对照）
    "AAssetManager", "AssetManager", "openAsset",
]

KEYWORD_RE = re.compile("|".join(KEYWORDS))

monitor = ConsoleTaskMonitor()
program = currentProgram
listing = program.getListing()
fm = program.getFunctionManager()
symbol_table = program.getSymbolTable()

for d in (OUT_ROOT, DECOMP_DIR):
    if not os.path.isdir(d):
        os.makedirs(d)

summary = []
t_start = time.time()


def log(msg):
    print("[re-export] %s" % msg)
    summary.append(msg)


# ---------------------------------------------------------------- 1) 符号 / 类型 / 虚表
log("dump symbols ...")
with open(os.path.join(OUT_ROOT, "symbols.csv"), "w") as f:
    f.write("address,type,name\n")
    count = 0
    for sym in symbol_table.getAllSymbols(True):
        try:
            f.write("%s,%s,%s\n" % (sym.getAddress(), sym.getSymbolType(),
                                    sym.getName().replace(",", " ")))
            count += 1
        except Exception:
            pass
log("symbols: %d" % count)

# ---------------------------------------------------------------- 2) 函数清单 + 调用边
log("dump functions + call graph ...")
funcs = []
with open(os.path.join(OUT_ROOT, "functions.csv"), "w") as f:
    f.write("address,name,size,signature\n")
    for fn in fm.getFunctions(True):
        try:
            body = fn.getBody()
            size = body.getNumAddresses() if body else 0
            f.write("%s,%s,%d,%s\n" % (fn.getEntryPoint(), fn.getName().replace(",", " "),
                                       size, str(fn.getSignature()).replace(",", " ")))
            funcs.append(fn)
        except Exception:
            pass
log("functions: %d" % len(funcs))

keyword_funcs = set()
callers_of = {}
callees_of = {}
with open(os.path.join(OUT_ROOT, "calls.csv"), "w") as f:
    f.write("caller,caller_name,callee,callee_name\n")
    for fn in funcs:
        try:
            if KEYWORD_RE.search(fn.getName()):
                keyword_funcs.add(fn.getEntryPoint())
            callees = list(fn.getCalledFunctions(monitor))
            for callee in callees:
                f.write("%s,%s,%s,%s\n" % (fn.getEntryPoint(), fn.getName().replace(",", " "),
                                           callee.getEntryPoint(),
                                           callee.getName().replace(",", " ")))
                callees_of.setdefault(fn.getEntryPoint(), set()).add(callee.getEntryPoint())
                callers_of.setdefault(callee.getEntryPoint(), set()).add(fn.getEntryPoint())
        except Exception:
            pass
log("keyword-named functions: %d" % len(keyword_funcs))

# ---------------------------------------------------------------- 3) 字符串 + 引用它的函数
log("dump strings + xrefs ...")
string_funcs = set()
with open(os.path.join(OUT_ROOT, "strings_xrefs.csv"), "w") as f:
    f.write("string,data_address,function_address,function_name\n")
    for data in listing.getDefinedData(True):
        try:
            value = data.getValue()
            if value is None or not isinstance(value, str):
                continue
            text = value.replace("\n", " ").replace(",", " ")
            if len(text) < 3:
                continue
            refs = data.getReferenceIterator() if hasattr(data, "getReferenceIterator") \
                else program.getReferenceManager().getReferencesTo(data.getAddress())
            seen = set()
            for ref in refs:
                fn = fm.getFunctionContaining(ref.getFromAddress())
                key = (ref.getFromAddress(),)
                if key in seen:
                    continue
                seen.add(key)
                fn_addr = fn.getEntryPoint() if fn else "?"
                fn_name = fn.getName() if fn else "?"
                f.write("%s,%s,%s,%s\n" % (text, data.getAddress(), fn_addr,
                                           str(fn_name).replace(",", " ")))
                if fn:
                    if KEYWORD_RE.search(text) or KEYWORD_RE.search(fn.getName()):
                        string_funcs.add(fn.getEntryPoint())
        except Exception:
            pass
log("string-referencing functions of interest: %d" % len(string_funcs))

# ---------------------------------------------------------------- 4) 反编译（命中 + 上下各一层）
targets = set(keyword_funcs) | set(string_funcs)
for addr in list(targets):
    targets |= callers_of.get(addr, set())
    targets |= callees_of.get(addr, set())
log("decompile targets: %d (cap %d)" % (len(targets), MAX_DECOMPILE))

decompiler = DecompInterface()
decompiler.openProgram(program)

def sanitize(name):
    return re.sub(r"[^A-Za-z0-9_.+-]", "_", name)[:80]

done = 0
failed = 0
for addr in sorted(targets):
    if done >= MAX_DECOMPILE:
        log("hit decompile cap, stopping")
        break
    fn = fm.getFunctionAt(addr) or fm.getFunctionContaining(addr)
    if fn is None:
        continue
    path = os.path.join(DECOMP_DIR, "%s_%s.c" % (fn.getEntryPoint(), sanitize(fn.getName())))
    if os.path.exists(path):
        continue
    try:
        res = decompiler.decompileFunction(fn, 45, monitor)
        if not res or not res.decompileCompleted():
            failed += 1
            continue
        with open(path, "w") as f:
            f.write("// %s  %s\n// signature: %s\n\n" % (fn.getEntryPoint(), fn.getName(),
                                                         fn.getSignature()))
            f.write(res.getDecompiledFunction().getC())
        done += 1
        if done % 100 == 0:
            log("decompiled %d ..." % done)
    except Exception:
        failed += 1

log("decompiled files: %d (failed %d)" % (done, failed))
log("elapsed: %.1f s" % (time.time() - t_start))

with open(os.path.join(OUT_ROOT, "summary.txt"), "w") as f:
    f.write("\n".join(summary) + "\n")
print("[re-export] DONE -> %s" % OUT_ROOT)
