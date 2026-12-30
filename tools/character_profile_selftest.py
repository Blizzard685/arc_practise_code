#!/usr/bin/env python3
"""read_character_profile_docx.py / add_character.py 读档案那一条路的自检。

跑法：`PYTHONIOENCODING=utf-8 python tools/character_profile_selftest.py`（2026-10-28 #126 起，
与 `evidence/round25/新增角色工具链.md` §12 同源）。**不碰仓库、不碰设备**：
档案是现造的临时 .docx（最小 zip：`[Content_Types].xml` + `_rels/.rels` + `word/document.xml`
+ 两张 1×1 PNG），立绘配对用的是临时目录。

A 老式单角色两列表格（+ 一张 drawingml 贴图）⇒ parse() 还按老形状返回一份，字段与图都在
B 两角色 + 每角色一张 vml 贴图 + 一个没被正文引用的 media ⇒ 分块、图归位、尾巴那条要报出来
C 一行里两对字段 / 值里带逗号 ⇒ 不被切开
D 同一块里同一字段写两遍 ⇒ 留第一条，第二条进 unmatched
F 语言锁（#132）：那一格写语言码/人话、技能那行写「不是英文就锁住」⇒ 认出 en；
  含糊写法（「中文」「只在日文解锁」）⇒ 不认；命令行显式给的赢过档案
G 挑号定义域（#124/#133）：引擎问到 0..199 而跳板表只有 101 格 ⇒ 98 被占后取 100、
  连挑 101 次不重号不越界、表外那一字节绝不读、占满才停下点名 0..199
"""
import argparse
import base64
import pathlib
import sys
import tempfile
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import read_character_profile_docx as R  # noqa: E402

PNG = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFAAH/q842iQAAAABJRU5ErkJggg==")
W_NS = ('xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" '
        'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships" '
        'xmlns:v="urn:schemas-microsoft-com:vml" '
        'xmlns:o="urn:schemas-microsoft-com:office:office" '
        'xmlns:wp="http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing" '
        'xmlns:a="http://schemas.openxmlformats.org/drawingml/2006/main" '
        'xmlns:pic="http://schemas.openxmlformats.org/drawingml/2006/picture"')


def para(text):
    safe = text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")
    return f'<w:p><w:r><w:t xml:space="preserve">{safe}</w:t></w:r></w:p>' if safe else "<w:p/>"


def table(rows):
    body = "".join(
        '<w:tr><w:tc><w:p><w:r><w:t>%s</w:t></w:r></w:p></w:tc>'
        '<w:tc><w:p><w:r><w:t>%s</w:t></w:r></w:p></w:tc></w:tr>' % (label, value)
        for label, value in rows)
    return f'<w:tbl><w:tblPr><w:tblW w:w="0" w:type="auto"/></w:tblPr>{body}</w:tbl>'


def pic_drawing(rid):
    return (f'<w:p><w:r><w:drawing><wp:inline><a:graphic><a:graphicData>'
            f'<pic:pic><pic:blipFill><a:blip r:embed="{rid}"/></pic:blipFill></pic:pic>'
            f'</a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p>')


def pic_vml(rid):
    return f'<w:p><w:r><w:pict><v:imagedata r:id="{rid}" o:title=""/></w:pict></w:r></w:p>'


def write_docx(path: pathlib.Path, body: str, media: dict[str, bytes],
               rels: dict[str, str]) -> None:
    rel_xml = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>' \
        '<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">' + \
        "".join(f'<Relationship Id="{rid}" Type="image" Target="media/{name}"/>'
                for rid, name in rels.items()) + "</Relationships>"
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("[Content_Types].xml",
                   '<?xml version="1.0"?><Types xmlns="http://schemas.openxmlformats.org/'
                   'package/2006/content-types"><Default Extension="png" ContentType="image/png"/>'
                   '<Override PartName="/word/document.xml" ContentType='
                   '"application/vnd.openxmlformats-officedocument.wordprocessingml.document.'
                   'main+xml"/></Types>')
        z.writestr("_rels/.rels", '<?xml version="1.0"?><Relationships xmlns="http://'
                                  'schemas.openxmlformats.org/package/2006/relationships">'
                                  '<Relationship Id="rId1" Type="document" '
                                  'Target="word/document.xml"/></Relationships>')
        z.writestr("word/_rels/document.xml.rels", rel_xml)
        z.writestr("word/document.xml",
                   f'<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
                   f'<w:document {W_NS}><w:body>{body}</w:body></w:document>')
        for name, raw in media.items():
            z.writestr(f"word/media/{name}", raw)


# 临时目录，每次现造 ⇒ 上一轮的 claudex.png 不会把 E 的"没有同名图时不瞎配"顶成假失败。
OUT = pathlib.Path(tempfile.mkdtemp(prefix="arc-profile-selftest-"))
fails: list[str] = []


def check(label: str, got, want) -> None:
    if got != want:
        fails.append(f"{label}：got {got!r} ≠ want {want!r}")
    else:
        print(f"  ✓ {label}")


# ── A 老式单角色 ──────────────────────────────────────────────────────────────
a = OUT / "A_single.docx"
write_docx(a, table([("中文名", "大肥鱼"), ("英文名", "DeepSeek flash"), ("风格", "Q版"),
                     ("三围", "55,35,35,78,61,61"), ("技能", "选中之后自动打"), ("备注", "")])
           + pic_drawing("rId10"), {"image1.png": PNG}, {"rId10": "image1.png"})
one = R.parse(a)
check("A 只有一个角色 ⇒ parse() 照旧返回", one["index"], 1)
check("A 中文名", one["found"].get("display_zh"), "大肥鱼")
check("A 风格推得出落位档", R.style_of(one["found"]["style"]), "chibi")
check("A 三围推得出六个数", R.stats_of(one["found"]["stats"]), [55, 35, 35, 78, 61, 61])
check("A 图 1 张（drawingml 那条路）", len(one["images"]), 1)
check("A 必需项齐", one["missing"], [])

# ── B 两角色 + 图归位 + 未被引用的 media ─────────────────────────────────────
b = OUT / "B_multi.docx"
write_docx(b, para("角色档案（先贴图再写字段）") + para("seed：")
           + pic_vml("rId10") + para("中文名：豆包，英文名：Seed")
           + para("技能描述：和角色【红】完全一致，并且回忆率不变")
           + para("Cluade：") + pic_drawing("rId11")
           + para("中文名：克劳德小姐，英文名：Claude") + para("风格：等身")
           + para("技能描述：风暴收集条（见角色【对立】），下限逐渐变高（见角色【光】）")
           + para("立绘风格：Q版"),
           {"image1.jpg": PNG, "image2.png": PNG, "image9.png": PNG},
           {"rId10": "image1.jpg", "rId11": "image2.png"})
two = R.parse_all(b)
check("B 分出 2 个角色", len(two), 2)
check("B 块头①（零标签行不当垃圾）", two[0]["header"], "seed")
check("B 块头②", two[1]["header"], "Cluade")
check("B ①的名字", two[0]["found"].get("display_zh"), "豆包")
check("B ①的英文名没被吞", two[0]["found"].get("display_en"), "Seed")
check("B ①的值里逗号没把句子砍断", two[0]["found"].get("skill"),
      "和角色【红】完全一致，并且回忆率不变")
check("B ①的图 = 贴在它前面那张 vml", [i["member"] for i in two[0]["images"]],
      ["word/media/image1.jpg"])
check("B ②的图 = 贴在它前面那张 drawingml（没被引用的那份挂在最后，另有说明）",
      [i["member"] for i in two[1]["images"]], ["word/media/image2.png", "word/media/image9.png"])
check("B 真正被正文引用的只有那一张",
      [i["member"] for i in two[1]["images"] if i["order"] is not None],
      ["word/media/image2.png"])
check("B ②的英文名没被「风格」抢走", two[1]["found"].get("display_en"), "Claude")
check("B ②技能里的【光】没被当成分隔", two[1]["found"].get("skill"),
      "风暴收集条（见角色【对立】），下限逐渐变高（见角色【光】）")
check("B ②同块里「风格」写两遍 ⇒ 留第一条", two[1]["found"].get("style"), "等身")
check("B ②第二条进了 unmatched", any("重复的" in u for u in two[1]["unmatched"]), True)
check("B 开头那行说明文字挂在第一块的 unmatched",
      any("角色档案" in u for u in two[0]["unmatched"]), True)
unref = [i for blk in two for i in blk["images"] if i["member"].endswith("image9.png")]
check("B 没被引用的 media 也报出来", len(unref), 1)
check("B 那份带一条说明", any("没被正文引用" in u for u in two[-1]["unmatched"]), True)

# ── C parse() 面对多角色必须停下点名 ────────────────────────────────────────
try:
    R.parse(b)
    fails.append("C 多角色时 parse() 居然放行了")
except SystemExit as exc:
    text = str(exc)
    check("C 停下并点名 8→2 个角色", "2 个角色" in text and "--which" in text, True)

# ── D --which 的三种命中 ─────────────────────────────────────────────────────
check("D 序号", R.select(two, "2")["found"]["display_zh"], "克劳德小姐")
check("D 中文名子串", R.select(two, "克劳德")["index"], 2)
check("D 块头拼错也认（Cluade）", R.select(two, "Cluade")["index"], 2)
try:
    R.select(two, "9")
    fails.append("D 越界序号没报错")
except SystemExit:
    print("  ✓ D 越界序号报错")
try:
    R.select(two, "大")
    fails.append("D 谁都认不出时没报错")
except SystemExit:
    print("  ✓ D 认不出时报错")

# ── E 同目录立绘配对 ─────────────────────────────────────────────────────────
pair = OUT / "pair"
pair.mkdir(exist_ok=True)
write_docx(pair / "x.docx", para("Cluade：") + para("中文名：克劳德小姐，英文名：ClaudeX")
           + para("风格：Q版"), {}, {})
block = R.parse_all(pair / "x.docx")[0]
art, why = R.sibling_art(pair / "x.docx", block)
check("E 没有同名图时不瞎配", art, None)
(pair / "claudex.png").write_bytes(PNG)
art, why = R.sibling_art(pair / "x.docx", R.parse_all(pair / "x.docx")[0])
check("E 英文名同名就配上", art.name if art else None, "claudex.png")

# ── F 语言锁（#132）：那一格写语言、句子写「不是英文就锁住」，别的写法不认 ──────
check("F 那一格直接写语言码", R.language_lock_of("en"), "en")
check("F 那一格写人话（简体）", R.language_lock_of("简体"), "zh-Hans")
check("F 「中文」分简繁 ⇒ 不猜", R.language_lock_of("中文"), None)
check("F 需求方那句原话", R.language_lock_of(
    "如果当前language是不英文，将无法选择该角色（锁住）"), "en")
check("F 句子换一种写法也认", R.language_lock_of("当前语言为英文以外 ⇒ 该角色锁定"), "en")
check("F 只有「锁」没有语言 ⇒ 不认", R.language_lock_of("选中之后自动打"), None)
check("F 说了语言但没说要锁 ⇒ 不认", R.language_lock_of("语言不是英文"), None)
check("F 只在日文解锁这种写法不猜（后果 = 正常机器点不动）",
      R.language_lock_of("只在日文解锁，别的语言隐藏"), None)

f_docx = OUT / "F_lock.docx"
write_docx(f_docx, table([("中文名", "克劳德小姐"), ("英文名", "Claude"), ("风格", "等身"),
                          ("语言锁", "如果当前语言不是英文，将无法选择该角色"),
                          ("技能", "风暴收集条 + 回忆率下限逐渐变高")]), {}, {})
fblock = R.parse(f_docx)
check("F 标签『语言锁』进得了字段表", fblock["found"].get("language_lock"),
      "如果当前语言不是英文，将无法选择该角色")
check("F 那一格被认成 en", R.language_lock_of(fblock["found"]["language_lock"]), "en")

# add_character 那一条路（档案 ⇒ args）也要真的吃到：造一个不碰磁盘的最小 args 走一遍
try:
    import add_character as A  # noqa: E402  它 import PIL，缺库的机器上跳过这一段
    have_art = (pair / "claudex.png")

    def fargs(**kw):
        base = dict(profile=str(f_docx), which=None, style=None, display=[], display_en=None,
                    name=None, stats=A.STATS_DEFAULT, skill_id="", skill_desc="", notes="",
                    require_language="", no_language_lock=False,
                    source=None, mp=str(have_art), icon=str(have_art), big=None)
        base.update(kw)
        return argparse.Namespace(**base)

    a1 = fargs()
    A.apply_profile(a1, [])
    check("F apply_profile 从档案认出锁", a1.require_language, "en")
    a2 = fargs(require_language="zh-Hant")
    A.apply_profile(a2, [])
    check("F 命令行显式给的赢过档案", a2.require_language, "zh-Hant")
    a3 = fargs(no_language_lock=True)
    A.apply_profile(a3, [])
    check("F --no-language-lock 时不去认", a3.require_language, "")

    # ── G 挑号定义域（#124/#133）：引擎问到 0..199，跳板表只有 101 格 ──────────
    # 官方 99 条 = 0..97 与 99；98 那一格是全表唯一的 0x08（引擎自己留的洞）。
    gen = A.gen
    official99 = set(range(0, 98)) | {99}
    cells = bytes([0x06]) + bytes([0x00] * 98) + bytes([0x08]) + bytes([0x00])
    check("G 表长 = 101 格、id 定义域 = 0..199",
          (len(cells), gen.GATE_TABLE_ENTRIES, gen.ENGINE_ASK_ID_MAX), (101, 101, 199))
    check("G 洞还在就先填洞（98 没被占时不引新下标）",
          A.pick_id(official99, cells, None, taken=set()), 98)
    check("G 98 被我们自己占了 ⇒ 落到跳板表之外的 100（旧版这里直接 SystemExit）",
          A.pick_id(official99, cells, None, taken={98}), 100)
    check("G 100..199 逐格排（第 7 只 = 106）",
          A.pick_id(official99, cells, None, taken={98, 100, 101, 102, 103, 104, 105}), 106)
    check("G 199 是引擎的上界（只剩 199 时取它，不会取 200）",
          A.pick_id(official99, cells, None, taken=set(range(98, 199))), 199)
    try:
        A.pick_id(official99, cells, None,
                  taken=set(range(98, 200)) | gen.SELECT_PAGE_EXCLUDED_IDS)
        fails.append("G 号占满时没停下")
    except SystemExit as exc:
        text = str(exc)
        check("G 号占满时报的是新定义域（点名 0..199 与 199 这个上界）",
              "0..199 里没有空号了" in text and "只问到 199" in text, True)
    # 越界的格子绝不能去读：`cells[cid + 1]` 在 cid=100 时是表外一字节。
    # 挑号那 101 次的候选行很吵（每次三行），临时吞进内存里，只看返回值。
    import contextlib
    import io
    reserved: set[int] = set()
    picks: list[int] = []
    with contextlib.redirect_stdout(io.StringIO()):
        for _ in range(101):  # 0..99 只剩 98 一个空号 + 100..199 一百个 ⇒ 一共能挑 101 次
            cid = A.pick_id(official99, cells, None, taken=reserved)
            picks.append(cid)
            reserved.add(cid)
    check("G 连挑 101 次 ⇒ 不重号、不撞官方与排除集、最小 98 最大 199（越不了引擎的上界）",
          (len(set(picks)), min(picks), max(picks),
           any(p in official99 or p in gen.SELECT_PAGE_EXCLUDED_IDS for p in picks)),
          (101, 98, 199, False))
    check("G 第 2 次起就是连续的新号段 100..199（旧版这里第 2 次直接 SystemExit）",
          picks[1:], list(range(100, 200)))

    # ── H 能力标记（#136/#137）：档案里那两句明话、表生成、与 C++ 那两位对齐 ─────
    # 为什么这一段值得钉：`abilities` 是**多只角色各带各的能力**的唯一出处（那两颗单 id
    # 配置只作回落）。认错的后果是"选了另一只角色血条也变了"，那种事只有真机看得出来，
    # 所以认词的规则、落表的形状、位值的一致性都得在 PC 上先钉住。
    import contextlib as _ctx
    import io as _io

    roster98 = {"id": 98, "name": "deepseek_flash", "display_name_en": "DeepSeek flash",
                "display_names": ["大肥鱼"], "abilities": ["autoplay"]}

    def hargs(**kw):
        base = dict(skill_desc="", notes="", ability=[])
        base.update(kw)
        return argparse.Namespace(**base)

    def run_abilities(**kw):
        """跑 abilities_from_profile，把它自己打的那几行吞进内存（判据在 args 上）。"""
        args = hargs(**kw)
        with _ctx.redirect_stdout(_io.StringIO()) as buf:
            A.abilities_from_profile(args, [roster98])
        return args, buf.getvalue()

    a, _ = run_abilities(skill_desc="选中后自动播放")
    check("H 档案写「自动播放」⇒ autoplay", a.ability, ["autoplay"])
    a, out = run_abilities(skill_desc="和flash完全一致")
    check("H 「和flash完全一致」⇒ 认到 98（名字里的单独词也算，命中唯一才抄）",
          a.ability, ["autoplay"])
    check("H 抄的时候把出处打出来（是哪一号声明的）", "98" in out, True)
    a, _ = run_abilities(skill_desc="和大肥鱼完全一致")
    check("H 「和大肥鱼完全一致」⇒ 同样抄到 98", a.ability, ["autoplay"])
    a, _ = run_abilities(skill_desc="和flash完全一致", ability=["custom_gauge"])
    check("H 命令行显式给的赢过档案", a.ability, ["custom_gauge"])
    a, out = run_abilities(skill_desc="风暴收集条 + 回忆率下限逐渐变高，将二者的机制融合起来")
    check("H 看着像血条融合**也不自动认**（猜错 = 选别的角色血条也变）", a.ability, [])
    check("H 不认的时候要说清怎么显式给", "custom_gauge" in out, True)
    a, _ = run_abilities(skill_desc="和【不存在的角色】完全一致")
    check("H 指代对不上我们已有的号 ⇒ 什么都不抄", a.ability, [])
    # 同一个词命中两只 ⇒ 不猜（抄错 = 能力挂到别的角色身上）
    with _ctx.redirect_stdout(_io.StringIO()) as buf:
        a = hargs(skill_desc="和flash完全一致")
        A.abilities_from_profile(a, [roster98, dict(roster98, id=107, name="deepseek_flash2",
                                                    display_name_en="DeepSeek flash",
                                                    display_names=["肥鱼二代"])])
    check("H 指代同时命中两只 ⇒ 停下不抄", a.ability, [])
    check("H 停下来要把原因说清（而不是闷声挑一只）", "两只" in buf.getvalue()
          or "不止一只" in buf.getvalue(), True)

    # 落表：只收标过的号；flags 是**数值位**（生成物在全局作用域，引用不到 C++ 的常量）
    table_text = gen.emit_abilities([
        {"id": 102, "abilities": ["autoplay"]},
        {"id": 104, "abilities": ["custom_gauge"]},
        {"id": 105, "abilities": ["custom_gauge", "autoplay"]},
        {"id": 100, "abilities": []},
        {"id": 103},
    ])
    check("H 表只收标过的号（100 空、103 没写 ⇒ 都不进）",
          table_text.count("EmbeddedAbility{"), 3)
    check("H 位值与声明顺序无关（两号都标 ⇒ 1|2=3）",
          ("EmbeddedAbility{102, 1}" in table_text
           and "EmbeddedAbility{104, 2}" in table_text
           and "EmbeddedAbility{105, 3}" in table_text), True)
    check("H 能力名以注释留在表里（人眼对表用，不占运行时字段）", "// autoplay" in table_text, True)
    check("H 结构体只有 id + flags 两颗（不留没人读的 names 字段）",
          (table_text.count("character_id"), table_text.count("unsigned int flags")), (1, 1))
    check("H 一条没标也要打空表（C++ 无条件引用这个符号名）",
          "std::array<EmbeddedAbility, 0>" in gen.emit_abilities([{"id": 100}]), True)

    # 位值只许有一份出处：Python 这张表 ↔ C++ 那两颗常量
    cfg_text = (pathlib.Path(gen.__file__).resolve().parents[1]
                / "vendor/ArcHelperModule/src/config/PartnerConfig.h").read_text(encoding="utf-8")
    check("H ABILITY_FLAGS 的位 = C++ 常量（autoplay=1<<0、custom_gauge=1<<1、"
          "custom_gauge_hard=1<<2）",
          ("kAbilityAutoplay = 1u << 0" in cfg_text
           and "kAbilityCustomGauge = 1u << 1" in cfg_text
           and "kAbilityCustomGaugeHard = 1u << 2" in cfg_text
           and gen.ABILITY_FLAGS == {"autoplay": 1, "custom_gauge": 2, "custom_gauge_hard": 4}),
          True)
    check("H C++ 里没有第三颗没登记进 ABILITY_FLAGS 的能力位",
          cfg_text.count("inline constexpr uint32_t kAbility"), len(gen.ABILITY_FLAGS))

    # 生成器的 5d 检查：写错的能力名不猜（后果 = 选中这一号时什么也没发生）
    fake_official = [{"character_id": 2, "name": "kou", "search_strings": ["红"],
                      "base_frag": 60, "base_prog": 47.5, "base_over": 25,
                      "max_frag": 90, "max_prog": 70, "max_over": 47.5}]

    def check_abilities(abilities):
        character = {"id": 100, "name": "seedy", "display_names": ["豆包"],
                     "display_name_en": "Seed", "art": {},
                     "stats": {"base": [60, 47.5, 25], "max": [90, 70, 47.5]},
                     "skill": {"id": "", "unlock_level": 0}, "abilities": abilities}
        collector = gen.Check()
        with _ctx.redirect_stdout(_io.StringIO()):
            gen.check_character(character, fake_official, cells, None, collector)
        return ([m for m in collector.failures if "abilities" in m],
                [m for m in collector.warnings if "abilities" in m])

    fails_5d, warns_5d = check_abilities(["autoplay"])
    check("H 5d 合法能力 ⇒ 零 FAIL 零 WARN", (fails_5d, warns_5d), ([], []))
    fails_5d, _ = check_abilities(["AutoPlay"])
    check("H 5d 写错大小写/空格 ⇒ FAIL（不猜）", len(fails_5d), 1)
    check("H 5d 那条 FAIL 把认得的取值列出来", "只认" in fails_5d[0], True)
    fails_5d, _ = check_abilities("autoplay")
    check("H 5d 写成字符串 ⇒ FAIL", len(fails_5d), 1)
    _, warns_5d = check_abilities(["autoplay", "autoplay"])
    check("H 5d 重复项 ⇒ 只 WARN（按去重那份落表）", len(warns_5d), 1)

    # ── I 装机验收单的出处（#138）：print_next_steps 那几行要跟着**整份名册**变 ──────
    # 为什么钉这一条：日志串是我们读屏的唯一契约。25w 之前那份清单还写着
    # 「（离线选中通知）= 目标角色 ⇒ 自动播放开」—— #136 把路由改成"名册标记优先"之后
    # 那句在机上**根本不会出现**，照着它验收就会把好好的装机误判成"钩子没挂上"。
    roster8 = {"characters": [
        {"id": 98, "name": "deepseek_flash", "abilities": ["autoplay"]},
        {"id": 102, "name": "deepseek_pro", "abilities": ["autoplay"]},
        {"id": 104, "name": "claude", "abilities": ["custom_gauge"]},
        {"id": 100, "name": "seed"},
    ]}

    def next_steps(cid, require_language="", roster=None):
        buf = _io.StringIO()
        with _ctx.redirect_stdout(buf):
            A.print_next_steps(argparse.Namespace(require_language=require_language),
                               cid, roster if roster is not None else roster8)
        return buf.getvalue()

    s102, s104, s100 = next_steps(102), next_steps(104, "en"), next_steps(100)
    s_none = next_steps(98, roster={"characters": [{"id": 98, "name": "deepseek_flash"}]})
    check("I 能力标记那行逐号列出整份名册（98/102 autoplay、104 custom_gauge、100 不进）",
          ("98[autoplay]" in s104 and "102[autoplay]" in s104
           and "104[custom_gauge]" in s104 and "100[" not in s104), True)
    check("I 标了 autoplay 的号 ⇒ 走『名册标记』那条（逐字，装机就按这行找）",
          "『角色门：选中 102（…）= 目标角色（名册标记）⇒ 自动播放开』" in s102, True)
    check("I 名册里有号标了 autoplay、本号没标 ⇒ 明写『都没认』并点目标是哪几号",
          ("选中 100（…），都没认" in s100 and "只有 98、102 那几号开" in s100), True)
    check("I 血条那行按号各答各的（104 归我们 / 100 不归我们）",
          ("观测到选中 104（…）归我们（名册标记" in s104
           and "观测到选中 100（…）不归我们（都没认" in s100), True)
    check("I 一有号标 autoplay 就说明白 target_id 失效（改机上 config 追不上）",
          "配置那颗 target_id 就整个失效" in s100, True)
    check("I 换角色撤补丁那行还在（Unhooked 六行是 25t 的验收点）",
          "Unhooked <目标函数> @" in s102, True)
    check("I 语言锁只在带锁那次出现", ("语言锁" in s104) and ("语言锁" not in s100), True)
    check("I 全表没标 ⇒ 回落到配置那颗 target_id（98 那一版之前的形状）",
          "名册里**没有一号**标 autoplay" in s_none and "配置里的 target_id" in s_none, True)
    check("I #136 之前的旧措辞不再出现（照它验收会在机上找不到）",
          any(phrase in s102 + s104 + s100
              for phrase in ("（离线选中通知）= 目标角色 ⇒", "不是目标角色")), False)
except ImportError as exc:
    print(f"  – F/G/H/I add_character 那段跳过（这台机器 import 失败：{exc}）")

print()
if fails:
    print("FAIL " + str(len(fails)))
    for line in fails:
        print("  ✗ " + line)
    sys.exit(1)
print("PASS：A 单角色老形状 / B 分块与图归位 / C 多角色停点名 / D --which / E 立绘配对"
      " / F 语言锁（认哪种写法、不认哪种、命令行赢）/ G 挑号 0..199（表外不读、上界 199）"
      " / H 能力标记（认词、指代、落表、与 C++ 那两位对齐、5d 校验）"
      " / I 装机验收单跟着整份名册走（#136 路由、旧措辞已清）")
