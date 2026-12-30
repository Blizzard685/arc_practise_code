#!/usr/bin/env python3
"""添加角色的前门：一份 Word 档案（或几个命令行参数）⇒ 角色建进工具链。

    python tools/add_character.py --profile 需求方的档案.docx      # 就这一条命令
    python tools/add_character.py --profile 角色及描述.docx --which 克劳德小姐 --style chibi
        # 一份档案里写了几个角色时点谁（他 2026-10-27 那份是 8 个）
    python tools/add_character.py --name my_char --display 我的角色 --display-en MyChar \
        --style chibi --source 白底原图.png   # 或 --mp + --icon（详情立绘另给 --big）三张成品图
        --skill-desc "选中后残片翻倍" [--skill-id xxx] [--stats 55,35,35,78,61,61] [--id 98]
    python tools/add_character.py --profile 档案.docx --require-language en   # 语言锁（#132）
        # 档案里写了「如果当前语言是不英文，将无法选择该角色」⇒ 不用给这一格，会自动认出来

档案模板 = `python tools/make_character_profile_docx.py 角色档案模板.docx`。
`--profile` 走 `tools/read_character_profile_docx.py`：中文名/英文名/风格/三围/技能写在文里，
原图直接贴在文档里（按像素面积最大那张当原图，抽出到 evidence/round<NN>/profile_images/）；
**档案里没贴图时**，会在档案同目录按英文名/块头配一张（配不出唯一的一张就不配，报出来）。
**命令行显式给的参数一律优先** —— 临时改一格不用回去改 Word。

它做四件事，顺序固定：
  1. 挑 id：只在引擎会问的定义域 0..199 里挑（`0x89cd80 cmp w21,#0xc8`），跳过官方已用的
     与选人页写死排除的 13 个；优先挑**官方那一格是 0x08** 的空号 —— 那是引擎自己留的洞，
     填洞不引入新下标；0..99 占满之后才用 100..199（跳板表没有这些格，`cmp w9,#0x64` +
     `b.hi` 落在和 id 98 那格 0x08 同一条臂上 ⇒ 不写字节，进选人页靠构造抬升、
     显示名靠我们的钩子；这一档**真机还没验过**，装机第一站只看这两件事）。
  2. 出图：`--source` 走 tools/char_assets.py（按官方量出来的画布与落位裁三张：
     立绘卡 `_mp`、头像 `_icon`、详情立绘 `_big`），落位档用 `--style`；
     `--mp/--icon/--big` 就照用；两条都会落在 evidence/round<NN>/char<id>/ 里留证。
  3. 写 manifest：configs/custom_partners.json 追加一条（技能描述原样记进去；
     「我们侧实现的能力」走 `abilities` 那一格 —— autoplay / custom_gauge，见 #136）。
  4. 生成 + 全检：调 tools/gen_custom_partners.py，检查不过就回滚 manifest。

技能这条只**记录**不**猜测**：档案里那一行只有在**字面命中官方 99 条用过的技能名**时才当
`--skill-id` 用（引擎按名字查工厂，名字不在表里 = 挂上也没有效果；填错一个认得的 = 真的改
游玩行为），其余一律 id 留空、原文进描述。

语言锁（`--require-language` / 档案里的「语言锁」格）：标了的语言 != 引擎此刻的语言 ⇒ 这颗 id
**不进**「当前可玩搭档 id 名单」（并且把引擎名单里已有的那颗摘掉）⇒ 引擎自己在选人页给它上锁、
点不动 —— 就是没做这件事之前那一版的行为，所以我们不画锁、也不让格子消失。
识别只认「语言 + 不是英文 + 锁住」三样同时命中的那一句话，别的写法不猜（猜错 = 正常机器上
角色点不动，要到真机才看得出来）；命令行显式给的一律赢。
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import shutil
import sys

REPO = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tools"))

import char_assets  # noqa: E402  出三张规格图，直接在本进程里跑
import gen_custom_partners as gen  # noqa: E402  id 定义域与检查全部复用生成器
import read_character_profile_docx as profile_reader  # noqa: E402

MANIFEST = REPO / "configs/custom_partners.json"
STATS_DEFAULT = "55,35,35,78,61,61"
# 档案里写「auto play / 自动播放」时，id 通道是没有的（技能工厂 124 个字面量里没这条，
# 见 evidence/round23/技能分派表.md）⇒ 这条能力由我们实现，落点是 manifest 的
# `abilities`（#136）：标了 `autoplay` 的这一号被选中时角色门打开自动播放。
AUTOPLAY_WORDS = ("autoplay", "auto_play", "auto play", "自动播放", "自动打")
# 自制血条（风暴流血 + 宿命光下限融合）在档案里的那几种写法。认不出的不猜 ——
# 猜错的后果是"选了这只角色血条却变了"，那比"没变"严重。
GAUGE_WORDS = ("血条", "回忆率条", "收集条", "gauge", "流血", "下限")


def pick_id(official_ids: set[int], cells: bytes, want: int | None,
            taken: set[int] = frozenset()) -> int:
    """挑一个合法空号：先 0..99 里引擎留的洞，再 0..99 里本来就能造的空号，最后 100..199。

    `taken` 是**我们自己 manifest 里已经占掉的号**：官方 99 条占 0..97 与 99，0..99 里
    空号只有 98，而 98 已经是「大肥鱼」⇒ 不把它一起排除，自动挑号会选中一个正在用的号。

    为什么有第三档：装载循环问的是 **0..199**（`0x89cd80 cmp w21,#0xc8`，25v 真机
    「构造请求共 201 次」= −1 加 0..199），而跳板表只有 101 格、只服务 id 0..99。
    id ≥ 100 在 `Partner::Init` 里撞的是 `cmp w9,#0x64` + `b.hi 0xe1a140`，**这一条臂
    正是 id 98 那格 0x08 选的** ⇒ 对象形状和 98 完全一致，只是不读表、不需要闸门补丁；
    进不进选人候选数组只看 Init 的返回位，而返回位由我们的构造抬升（`IsCustomId`，
    不绑 id）决定。代价：这一档**真机还没见过**（25v 只到「实际返回=false」），
    且显示名两张表也只有 100 格 ⇒ 名字必须走我们的钩子。上限 199 是引擎自己的。
    """
    if want is not None:
        return want
    # 有跳板格的那一档（id 0..99）：`cells` 下标 = id + GATE_ID_BIAS，越界不读。
    in_table = gen.GATE_TABLE_ENTRIES - gen.GATE_ID_BIAS  # = 100
    free = [cid for cid in range(0, gen.ENGINE_ASK_ID_MAX + 1)
            if cid not in official_ids and cid not in taken
            and cid not in gen.SELECT_PAGE_EXCLUDED_IDS]
    holes = [cid for cid in free
             if cid < in_table and cells[cid + gen.GATE_ID_BIAS] == gen.GATE_BYTE_REJECTED]
    ordinary = [cid for cid in free
                if cid < in_table and cells[cid + gen.GATE_ID_BIAS] != gen.GATE_BYTE_REJECTED]
    beyond = [cid for cid in free if cid >= in_table]
    if holes:
        print(f"  候选（跳板格 0x08 = 引擎自己留的洞）：{holes} ⇒ 取 {holes[0]}")
        return holes[0]
    if ordinary:
        print(f"  候选（官方本来就能造的空号）：{ordinary} ⇒ 取 {ordinary[0]}"
              f"（不需要闸门补丁，但会引入一个官方从未用过的下标）")
        return ordinary[0]
    if beyond:
        shown = beyond if len(beyond) <= 10 else beyond[:10] + ["…"]
        print(f"  候选（跳板表之外的号，0..99 已被官方与我们占满）共 {len(beyond)} 个："
              f"{shown} ⇒ 取 {beyond[0]}")
        print(f"    这一档不读跳板表 ⇒ 不写任何字节；进选人页靠构造抬升，"
              f"显示名靠我们的名字钩子。")
        print(f"    ⚠ 100..{gen.ENGINE_ASK_ID_MAX} 真机尚未验证过（只在 25v 见过"
              f"「装载逐格：id=100 … 实际返回=false」），装机第一站只看这两件事。")
        return beyond[0]
    # 定义域是引擎造的：0..199 共 200 个号，官方 99 条占 0..97 与 99，剩下的号
    # 都在这三个排除集里（我们自己占的 + 选人页写死不要的 13 个）。
    raise SystemExit(
        f"0..{gen.ENGINE_ASK_ID_MAX} 里没有空号了"
        f"（官方 99 条占 0..97 与 99，其余被我们的 manifest 与选人页排除集占掉）。\n"
        f"  ⇒ 引擎的装载循环只问到 {gen.ENGINE_ASK_ID_MAX}，比这更大的号它自己造不出来"
        f"（填了也不进选人页）。\n"
        "  要再加角色只剩两条路，都得需求方先拍板：\n"
        "    ① 覆盖一个官方角色（他那个号从选人页消失，我们占那一格）；\n"
        "    ② 查引擎有没有第二条构造 id 的路（目前没有找到）。"
    )


def official_skill_names(official: list[dict]) -> set[str]:
    """官方 99 条真正用过的技能名（组合技能用 `|` 分隔，`skill_id_uncap` 也算）。"""
    names: set[str] = set()
    for record in official:
        for key in ("skill_id", "skill_id_uncap"):
            for part in str(record.get(key, "")).split("|"):
                if part:
                    names.add(part)
    return names


def skill_from_profile(value: str, official_names: set[str]) -> tuple[str, str]:
    """档案里那一行「技能」⇒ (skill_id, 描述)。字面命中官方技能名才当 id，否则只记描述。"""
    norm = re.sub(r"[^a-z0-9]+", "_", value.lower()).strip("_")
    for name in sorted(official_names, key=len, reverse=True):
        if name.strip("_") in norm:
            return name, value
    return "", value


# 「和 flash 完全一致」这类话里的指代词：需求方在档案里用它是**明写"照那一号来"**，
# 不是让我们猜。只在我们自己的 manifest 里找那一号（官方 99 条不在此列 —— 顶替官方
# 角色的能力是另一件事，得他点头），**恰好命中一只**才把它声明过的能力抄过来并说清出处；
# 命中多只就一条都不抄（抄错 = 能力挂到别的角色身上，那种事要到真机才看得出来）。
# 量词必须是**懒的**（`{1,20}?`）：档案原文连着写「和flash完全一致」时没有空格，贪婪的
# `{1,20}` 会把「完全」一起吞进指代词（后面的 `(?:完全)?` 本来就可有可无，正则就停不下来），
# 于是拿 "flash完全" 去比对、一只都对不上 ⇒ 该抄的能力静默没抄。
SAME_AS_PATTERN = re.compile(r"(?:和|与|跟)\s*[【\[]?([^\s】\]{]{1,20}?)[】\]]?"
                             r"\s*(?:角色)?\s*(?:完全)?一致")


def name_keys_of(character: dict) -> set[str]:
    """一只角色在档案里可能被怎么称呼 —— 「和 X 完全一致」那个 X 的取值集合。

    机器名与英文名各算三种写法（原样 / 去掉分隔符连写 / 拆开的**单独词**），中文名照原样。
    为什么要拆词：需求方写的是「和flash完全一致」，而 98 的机器名是 `deepseek_flash`、
    英文名是 `DeepSeek flash` —— 整名对不上，但那一个词就是他指的那只。
    只收长度 ≥4 的拉丁词：三两个字母（"pro"、"ost"）在别的句子里太容易撞车，
    而撞错的后果是**能力挂到别的角色身上**，那种事要到真机才看得出来。
    """
    keys: set[str] = set()
    values = {str(character.get("name", "")), str(character.get("display_name_en", ""))}
    values |= {str(n) for n in character.get("display_names") or []}
    for value in values:
        low = value.strip().lower()
        if not low:
            continue
        keys.add(low)
        joined = re.sub(r"[^a-z0-9]+", "", low)
        if joined:
            keys.add(joined)
        keys |= {token for token in re.split(r"[^a-z0-9]+", low) if len(token) >= 4}
    return keys


def inherit_from_our_kind(text: str, characters: list[dict]) -> dict | None:
    """档案那句「和 X 完全一致」里的 X，是不是我们自己已经建好的某一号。

    命中**恰好一只**才抄；命中多只 ⇒ 不抄并点名（猜错的后果同上一段）；一只都没命中 ⇒ 也不猜。
    官方 99 条不在这个集合里 —— 顶替官方角色的能力是另一件事，得他点头。
    """
    if not text:
        return None
    for match in SAME_AS_PATTERN.finditer(text):
        who = match.group(1).strip().lower()
        if not who:
            continue
        hits = [other for other in characters if who in name_keys_of(other)]
        if len(hits) == 1:
            return hits[0]
        if len(hits) > 1:
            print(f"  能力标记：「和 {who} 完全一致」在我们已有的角色里**不止一只**对得上 "
                  f"{[(h.get('id'), h.get('name')) for h in hits]} ⇒ 一条都不抄，"
                  f"要哪一只请用 --ability 明确给（或把那只的 id 写进档案）")
            return None
    return None


def abilities_from_profile(args, characters: list[dict]) -> None:
    """manifest 的 `abilities`（#136）：命令行显式给的赢，其次才是档案里那两句明话。

    只认两种写法，别的一律不猜：
      * 「自动播放 / auto play」这一类词 ⇒ `autoplay`（引擎的字面量表里没有这一条，
        所以 id 通道留空、能力靠名册标记生效）；
      * 「和 <我们已有的某一号> 完全一致」⇒ 抄那一号声明过的能力（出处会打在行里）。
    血条融合（`custom_gauge`）**不自动认**：档案里"收集条/血条"这些词也出现在别的角色
    那一段（GPT 那句就是），猜错的后果是"选了这只角色血条却变了"，比"没变"严重得多。
    看着像血条融合但没标 ⇒ 只提示，不动手。
    """
    if args.ability:
        return
    text = f"{args.skill_desc or ''} {args.notes or ''}"
    low = text.lower()
    if any(word in low for word in AUTOPLAY_WORDS):
        args.ability = ["autoplay"]
        print(f"  能力标记：档案那句里出现「自动播放」这一类词 ⇒ abilities=['autoplay']"
              f"（选中这一号时角色门会打开自动播放；引擎侧没有这个技能名，所以 skill id 仍留空。"
              f"不想要就加 --ability 空着别给，或在配置里把 partners.gate.enabled 关掉）")
        return
    other = inherit_from_our_kind(text, characters)
    if other and other.get("abilities"):
        args.ability = list(other["abilities"])
        print(f"  能力标记：档案写「和 {other.get('display_name_en') or other['name']}"
              f"（id {other['id']}）完全一致」⇒ 抄它声明过的能力 {args.ability}"
              f"（只在我们自己建好的那几号里找指代，官方角色不算）")
        return
    if any(word in low for word in GAUGE_WORDS) and "融合" in text:
        print(f"  能力标记：档案这句像在要**自制血条**（血条 + 融合），但我不自动认 ⇒ "
              f"要挂上去请显式给 --ability custom_gauge"
              f"（猜错的后果是选了别的角色血条也变，那种事要到真机才看得出来）")


def apply_profile(args, official: list[dict]) -> None:
    """--profile 只补"命令行没给"的那些格 ⇒ 显式参数一律赢。

    一份档案里可以写几个角色（需求方那份 `角色及描述.docx` 是 8 个）：`--which` 点谁建谁。
    没点、档案里又不止一个 ⇒ `parse()` 自己停下把名单打出来，**不会闷头建第一个**。
    """
    docx = pathlib.Path(args.profile)
    parsed = (profile_reader.select(profile_reader.parse_all(docx), args.which)
              if args.which else profile_reader.parse(docx))
    hard_missing = [item for item in parsed["missing"] if item != "style"]
    if hard_missing:
        raise SystemExit(
            f"档案 {args.profile} 缺必需项：{hard_missing}"
            "（中文名 / 英文名 / 立绘风格三样缺一不可；机器名由英文名推，不用写）。\n"
            "  逐项检查：段落写成 `中文名：大肥鱼`，或两列表格左列标签右列值。")
    found = parsed["found"]

    style = profile_reader.style_of(found["style"]) if found.get("style") else None
    if style:
        args.style = args.style or style
    elif args.style:
        print(f"  立绘风格：档案里{'没写' if not found.get('style') else '写得我认不出'}"
              f" ⇒ 用命令行给的 --style {args.style}（这一格是你给的，不是我猜的）")
    else:
        raise SystemExit("档案里没写『立绘风格』（或写的词我不认）⇒ 在档案里补一行"
                         "「立绘风格：Q版」或「立绘风格：等身」，或命令行给 --style chibi|full。\n"
                         "  这一格决定详情立绘的落位档，猜错就是「头大压屏」，所以不默认。")

    if not args.display:
        args.display = [found["display_zh"]] + [found[k] for k in ("display_ja", "display_ko")
                                                if found.get(k)]
    args.display_en = args.display_en or found.get("display_en")
    args.name = args.name or profile_reader.derive_name(args.display_en)
    if args.stats == STATS_DEFAULT and found.get("stats"):
        nums = profile_reader.stats_of(found["stats"])
        if nums is None:
            raise SystemExit(f"档案里的『三围』{found['stats']!r} 凑不出六个数"
                             "（base_frag,base_prog,base_over,max_frag,max_prog,max_over）")
        args.stats = ",".join(str(v) for v in nums)
    if found.get("skill") and not args.skill_id and not args.skill_desc:
        args.skill_id, args.skill_desc = skill_from_profile(found["skill"],
                                                           official_skill_names(official))
    args.notes = args.notes or found.get("notes", "")
    # 语言锁：档案『语言锁』那一格优先（它既能写语言 `en`/`简体`，也能写整句话），
    # 那一格没有才去读技能描述。认的写法只有 `language_lock_of` 里那两种，别的写法不猜 ——
    # 猜错的后果是角色在正常机器上点不动，那种事要到真机才看得出来。
    if not args.require_language and not args.no_language_lock:
        explicit = found.get("language_lock", "")
        for label, sentence in (("语言锁", explicit), ("技能描述", found.get("skill", ""))):
            detected = profile_reader.language_lock_of(sentence)
            if detected:
                args.require_language = detected
                print(f"  语言锁：档案的『{label}』{sentence!r} ⇒ require_language={detected}"
                      f"（引擎此刻不是 {detected} ⇒ 这颗 id 不进解锁名单，回到官方那种带锁、点不动；"
                      f"这一版不想要这一条就加 --no-language-lock）")
                break
        if not args.require_language and explicit:
            print(f"  语言锁：档案写了『语言锁』{explicit!r} 但我认不出要哪一份语言 ⇒ 不锁。"
                  f"要锁就写成 {' / '.join(gen.ENGINE_LANGUAGES)} 之一（也认 英文/日文/韩文/简体/繁体），"
                  f"或命令行给 --require-language <语言>")

    if not (args.source or args.mp or args.icon or args.big):
        # 正文真引用的那几张才算数：附件塞进来但没被引用的图，拿它当立绘 = 替他做决定。
        images = [i for i in parsed["images"] if i.get("w_h") and i.get("order") is not None]
        if not images:
            art, why = profile_reader.sibling_art(docx, parsed)
            if not art:
                raise SystemExit(f"没有可用的原图：{why}\n"
                                 "  ⇒ 把白底人物图贴进档案（贴在属于它的那个角色那一段里），"
                                 "或把图放在档案同目录、文件名用他的英文名，"
                                 "或命令行直接给 --source 路径")
            args.source = str(art)
            print(f"  原图：档案里没贴图 ⇒ 用同目录的 {art.name}（{why}）"
                  f"—— 认错一张立绘要到真机才看得出来，这一行请核对一眼")
        else:
            outdir = REPO / f"evidence/round{args.round}/profile_images"
            profile_reader.write_images(parsed, outdir)
            chosen = max(images, key=lambda i: i["w_h"][0] * i["w_h"][1])
            args.source = str(outdir / pathlib.Path(chosen["member"]).name)
            print(f"  原图：档案里 {len(images)} 张图，按像素面积最大取 "
                  f"{pathlib.Path(chosen['member']).name} {chosen['w_h'][0]}×{chosen['w_h'][1]}"
                  f"（白底/落位够不够格由 char_assets.py 与生成器判）")
    print(f"  档案：{found.get('display_zh')!r} / {found.get('display_en')!r}"
          f" / {args.style} ｜ 技能 {args.skill_id or '(不填 id)'}"
          f" ｜ 语言锁 {args.require_language or '(不锁)'}")


def validate_art_args(args) -> None:
    if bool(args.source) == bool(args.mp or args.icon or args.big):
        raise SystemExit("素材二选一：--source 一张白底原图，或 --mp + --icon 两张成品图"
                         "（详情立绘可另给 --big）")
    if args.source is None and not (args.mp and args.icon):
        raise SystemExit("--mp 与 --icon 要一起给（不给 --big 就少一张详情立绘，生成器会 WARN）")


def make_art(args, cid: int, outdir: pathlib.Path) -> dict[str, pathlib.Path]:
    """出三张规格图：立绘卡 `_mp`、头像 `_icon`、详情立绘 `_big`（引擎按 char/1080/ 要的那张）。"""
    outdir.mkdir(parents=True, exist_ok=True)
    if args.source:
        source = pathlib.Path(args.source)
        if not source.is_file():
            raise SystemExit(f"找不到原图：{source}")
        from_cutout = bool(args.from_cutout) or (
            args.from_cutout is None
            and source.suffix.lower() != ".jpg"
            and char_assets.looks_like_cutout(source))
        if from_cutout:
            print("  原图是透明底 ⇒ 跳过抠图，只按官方口径重新落位（--from-cutout）")
        argv = [str(source), "--id", str(cid), "--outdir", str(outdir), "--style", args.style]
        if args.tol is not None:
            argv += ["--tol", str(args.tol)]
        if args.seeds:
            argv += ["--seeds", args.seeds]
        if from_cutout:
            argv += ["--from-cutout"]
        # 直接在本进程里跑 char_assets.main —— 建一个角色不该再拉一个解释器起来
        rc = char_assets.main(argv)
        if rc != 0:
            raise SystemExit(f"出图失败（char_assets 返回 {rc}）⇒ 看上面它自己打的那一行原因")
        return {kind: outdir / f"{cid}_{kind}.png" for kind in ("mp", "icon", "big")}
    art = {}
    for kind in ("mp", "icon", "big"):
        src = getattr(args, kind)
        if not src:
            continue
        src = pathlib.Path(src)
        if not src.is_file():
            raise SystemExit(f"找不到素材：{src}")
        dst = outdir / f"{cid}_{kind}.png"
        if src.resolve() != dst.resolve():
            shutil.copyfile(src, dst)
        art[kind] = dst
    return art


def print_next_steps(args, cid: int, manifest: dict) -> None:
    """装机前该看哪几行日志 —— 逐字取自源码里的 ARC_LOGI，别照抄上一轮的清单。

    多只角色各带各的能力（#136）之后，这一份必须按**当前整份名册**算：角色门与自制
    技能都先看"名册里标没标过任何一号"，所以第 2 只角色进场就会改掉第 1 只的那几行。
    """
    # 下面这份"日志里必须有哪几行"是按**当前整份名册**算出来的，不是按本号一个人算的：
    # 角色门与自制技能那两条路（#136）都看"名册里标没标过任何一号"，所以第 2 只角色进场
    # 就会改掉第 1 只的日志 —— 照抄上一轮那份清单必然对不上。
    declared = {str(c.get("id")): [str(a) for a in (c.get("abilities") or [])]
                for c in manifest["characters"]}
    marked_all = "、".join(f"{i}[{'+'.join(v)}]" for i, v in sorted(declared.items(),
                                                                key=lambda kv: int(kv[0])) if v)
    autoplay_ids = [i for i, v in sorted(declared.items(), key=lambda kv: int(kv[0]))
                    if "autoplay" in v]
    gauge_ids = [i for i, v in sorted(declared.items(), key=lambda kv: int(kv[0]))
                 if "custom_gauge" in v]

    print("下一步（顺序别换，构建之后不许再改源码）：")
    print("  1. cd vendor/ArcHelperModule && powershell -File build.ps1 --rel")
    print("  2. python vendor/ArcHelperModule/tests/verify_profile.py 7.0.1f")
    print("  3. python tools/check_roster_merge.py")
    print("  4. 打包真机验收。装机即生效，**不用改机上任何配置**（六个开关默认就开："
          "allow_id_gate / allow_force_construct / allow_display_name / allow_unlock_list /"
          " allow_language_lock / allow_select_notify）。"
          "日志里必须有下面这几行（逐字对照，缺一行就是有一环没成立）：")
    print(f"     『新增角色：N 条待追加（id=…）｜ 技能名=…（空=各号按名册自己带的那份）｜ "
          f"能力标记=… ｜ 停用=… ｜ 引擎闸门：…』⇒ 能力标记那格应当逐号写出 "
          f"**{marked_all or '(全表没标)'}**；这行是名册标记唯一出处，"
          f"本号 {cid} 的标记在这行里找不到 = 生成器没落成")
    print("     『构造探针：已挂在 … ｜ 抬升返回值：功能路径开着 …』⇒ 抬升是默认功能，不是探针")
    print(f"     『构造抬升（功能路径）：… id={cid} 引擎答 false ⇒ 交回 true』⇒ 它靠抬升进记录数组")
    print(f"     『名册自证（…）：引擎记录数组 … ｜ 我们的 id {cid} 在=是』")
    print("     『显示名钩子：已挂在 模块+0x17810a4（入口指纹四条全对上）｜ 名字表：…』⇒ 名字那行有字")
    print(f"     『解锁名单钩子：已挂在 模块+0xb08360…』+『第N次注入 ｜ src X 条 ⇒ 交给 assign 的 X+1 条"
          f"（补 id {cid}）』⇒ 锁该消失（25p 真机：注入 1 次、条件一『98 命中 1 次 ⇒ 不上锁』、屏上无锁）"
          f"（名单是整份一起注 ⇒ X 是名册里所有没被引擎自己收录的号，不止本号）")
    if args.require_language:
        print(f"     这颗带**语言锁**（只在 {args.require_language} 解锁）：切到别的语言时那两行换成"
              f"『语言锁：引擎此刻语言=… ≠ 要求 {args.require_language} ⇒ id {cid} 不进解锁名单（第N次）』"
              f"＋活动量里的『语言锁扣下 N 次』⇒ 屏上回到带锁、点不动。"
              f"锁长什么样只能真机看得出来 ⇒ 验收要切一次界面语言，两边各看一屏")
    print("     『剪枝闸（…）… ⇒ 注进去的 id 不会被剪』")
    print(f"     『角色门：离线选中通知已挂在 模块+0x815d88（头 6 条逐条核过）；只对 x30=模块+0x1604648 "
          f"那一次动手 …』⇒ 离线点中也自动打（25r 起才有这条扳机；25s 才修好判定，前两行 25r 真机断在"
          f"「别的来路」）")
    if autoplay_ids:
        if str(cid) in autoplay_ids:
            print(f"     『角色门：选中 {cid}（…）= 目标角色（名册标记）⇒ 自动播放开』"
                  f"+『自动播放：运行期开启（…）｜ 钩子与判定补丁：已就位 ⇒ 进歌会自己消音符』"
                  f"（本号标了 autoplay ⇒ 走名册标记，不再依赖配置里那颗 target_id）")
        else:
            print(f"     『角色门：选中 {cid}（…），都没认（target_id=… 只在名册没标任何一号时才看）；"
                  f"自动播放不是角色门开的，不动』⇒ 本号没标 autoplay ⇒ 自动播放归引擎，"
                  f"我们一格都不动（只有 {('、'.join(autoplay_ids))} 那几号开）")
        print(f"     换成**没标**autoplay 的号时：『角色门：选中 …（…），都没认（target_id=… 只在名册"
              f"没标任何一号时才看）… ⇒ 自动播放关回去（引擎已回到原版）』"
              f"+『自动播放：判定补丁已还原（4 处，真人输入回到原版窗口）』+ 六行"
              f"『Unhooked <目标函数> @ …』⇒ 从{('、'.join(autoplay_ids))}换到没标的号时，"
              f"真人的判定窗口必须回到原版（25s 的教训：只翻原子量不撤补丁 = 打到了判 LOST；"
              f"钩子留在引擎里 = 帧率 down，见报告.md §16.23）")
        print("     ※ 名册里只要有**任意一号**标了 autoplay，配置那颗 target_id 就整个失效"
              "（`AbilityDeclared` 短路，#136）⇒ 想要自动播放的号必须在 manifest 的 abilities 里"
              "自己标；光改机上 config 追不上（机上那份 config 是首启落盘的，改了也不顶用）")
    else:
        print("     名册里**没有一号**标 autoplay ⇒ 自动播放这一路整个回到配置那颗 target_id "
              "单 id 开关（『角色门：选中 …= 目标角色（配置里的 target_id）⇒ 自动播放开』），"
              "没选中的号是『…都没认 …不动』")
    if gauge_ids:
        print(f"     『自制技能：观测到选中 {cid}（…）{'归我们' if str(cid) in gauge_ids else '不归我们'}"
              f"（{'名册标记' if str(cid) in gauge_ids else '都没认'}；配置 partner_id=… 只在名册没标"
              f"任何一号时才看） ⇒ …』血条这一路按号各答各的：标了 custom_gauge 的是 "
              f"**{('、'.join(gauge_ids))}** ⇒ 那一局的血条归我们（流血 + 下限逐渐变高），"
              f"其余号『血条交回引擎，我们一格都不写』（同样见『新增角色：…能力标记=…』那行的"
              f"路由，两条路同一个口径 #136）")
    print("     『闸门（开机第一次资产打开）：已写 1 格（… ｜ 0x08 → 0x00）』⇒ 只证明写过，不证明生效"
          "（改表那条路已作废，见报告.md §10.4）")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", help="需求方的角色档案（.docx）：名字/风格/三围/技能 + 贴在文里的原图")
    ap.add_argument("--which", metavar="N|名字",
                    help="一份档案里有几个角色时点谁（序号从 1 起，也认中文/英文名/块头）")
    ap.add_argument("--name", help="官方命名口径：小写、下划线、无空格（不给就由英文名推）")
    ap.add_argument("--display", action="append", default=[],
                    help="界面显示名，可重复（官方顺序：中 / 日 / 韩）")
    ap.add_argument("--display-en", help="英文名：界面切英文时靠它（写死在 .mo 里的英文我们不改）")
    ap.add_argument("--style", choices=("full", "chibi"),
                    help="详情立绘落位档：full=等身，chibi=Q 版（不给默认 full）")
    ap.add_argument("--source", help="白底原图：交给 tools/char_assets.py 出三张规格图")
    ap.add_argument("--mp", help="现成的立绘卡（895×873 RGBA）")
    ap.add_argument("--icon", help="现成的头像（170×170，菱形掩码）")
    ap.add_argument("--big", help="现成的详情立绘（1800×1800 RGBA，引擎按 char/1080/ 要的那张）")
    ap.add_argument("--from-cutout", action="store_true", default=None,
                    help="强制把 --source 当透明底（默认自己量一圈 α 判）")
    ap.add_argument("--tol", type=float, help="抠图容差，透传 char_assets.py")
    ap.add_argument("--seeds", help="要删的背景口袋坐标，透传 char_assets.py")
    ap.add_argument("--skill-desc", default="", help="技能描述（只记录，不作为生效依据）")
    ap.add_argument("--skill-id", default="", help="官方技能名；留空 = 无技能（官方 11 条的形状）")
    ap.add_argument("--require-language", default="", metavar="语言",
                    help="语言锁：只有引擎此刻是这一份语言时，才把这颗 id 注进解锁名单"
                         "（对不上 ⇒ 引擎自己给它上锁、点不动）。留空 = 不锁。"
                         "取值 en / ja / ko / zh-Hans / zh-Hant（大小写随意），"
                         "档案里写「语言不是英文就锁住」会自动认出 en")
    ap.add_argument("--no-language-lock", action="store_true",
                    help="顶掉档案里的语言锁：这一版先不要锁（与 --require-language 互斥）")
    ap.add_argument("--skill-unlock-level", type=int, default=0)
    ap.add_argument("--ability", action="append", default=[], metavar="能力",
                    help="这只角色自己声明的「我们实现的能力」，可重复："
                         "autoplay=选中时开自动播放，custom_gauge=选中时接管血条"
                         "（风暴流血 + 宿命光下限融合）。"
                         "标了就不必再改配置里那两颗单 id 开关（多只角色各带各的）")
    ap.add_argument("--stats", default=STATS_DEFAULT,
                    help="base_frag,base_prog,base_over,max_frag,max_prog,max_over"
                         "（默认照官方 id 0 的原值）")
    ap.add_argument("--notes", default="", help="备注（只进 manifest 留证，引擎不看）")
    ap.add_argument("--char-type", type=int, default=0)
    ap.add_argument("--id", type=int, help="指定 id；不给就自动挑合法空号")
    ap.add_argument("--round", default="25", help="证据目录 evidence/round<N>/")
    args = ap.parse_args()

    manifest = gen.load_manifest(MANIFEST)
    apk = pathlib.Path(manifest["reference_apk"])
    so = REPO / manifest.get("engine_so", "vendor/7.0.1f/libcocos2dcpp.so")
    official = gen.official_records(apk)
    cells = gen.gate_cells(so)
    official_ids = {record["character_id"] for record in official}

    if args.profile:
        apply_profile(args, official)
    # 能力标记（#136）：先把命令行那格的取值核一遍，再决定要不要从档案里认。
    if args.ability:
        unknown = [a for a in args.ability if a not in gen.ABILITY_FLAGS]
        if unknown:
            raise SystemExit(
                f"--ability {unknown} 不是认得的能力（只认 {sorted(gen.ABILITY_FLAGS)}）"
                "⇒ 猜错的后果是选中这一号时什么也没发生，那一半要到真机才看得出来")
    abilities_from_profile(args, manifest["characters"])
    if args.no_language_lock:
        if args.require_language:
            raise SystemExit("--no-language-lock 与 --require-language 是反话，不能同时给"
                             "（要锁只给后者，不要锁只给前者）")
        args.require_language = ""
        print("  语言锁：--no-language-lock ⇒ 这颗不带锁标记（档案里那句话只进描述、不上锁）。"
              "已经装到机上的那一版想临时换口径：配置里 `allow_language_lock=false`"
              "把所有锁一起关掉，重启游戏进程就生效，不用重打包")
    # 命令行那格也认人话（`EN` / `简体`），但**只认到引擎真会给出的那五份语言为止**：
    # 认不出的值不拦下来 = 那颗锁永远对不上，角色在什么语言下都点不动。
    if args.require_language:
        want = (args.require_language if args.require_language in gen.ENGINE_LANGUAGES
                else profile_reader.language_lock_of(args.require_language) or "")
        if not want:
            raise SystemExit(
                f"『语言锁』{args.require_language!r} 不是引擎会给出的语言取值"
                f"（{' / '.join(gen.ENGINE_LANGUAGES)}；也认 英文/日文/韩文/简体/繁体 这种写法）"
                f"⇒ 这一条锁永远对不上，角色任何语言下都点不动。\n"
                f"  要**不锁**就把它留空（命令行别给这一格，档案里那一格清空，或加 --no-language-lock）。")
        args.require_language = want
    args.style = args.style or "full"
    if not args.display_en:
        raise SystemExit("缺英文名（--display-en 或档案里的『英文名』）⇒ 界面切到 en 时"
                         "这个名字会交回空串：官方英文名写死在名字分派表的臂体里，我们不改 .mo，"
                         "只能自带（生成器这一条是 FAIL，见报告.md §16.9）")
    args.name = args.name or profile_reader.derive_name(args.display_en)
    if not args.name:
        raise SystemExit("推不出机器名：英文名里一个小写字母或数字都没有 ⇒ 直接给 --name")
    validate_art_args(args)

    cid = pick_id(official_ids, cells, args.id,
                  taken={int(c["id"]) for c in manifest["characters"]})
    if any(c["id"] == cid for c in manifest["characters"]):
        raise SystemExit(f"id {cid} 已经在 manifest 里（configs/custom_partners.json）"
                         f"⇒ 自动挑号不会选它，这一条是你用 --id 明确指定的；"
                         f"要顶替就先把它从 manifest 里删掉")

    stats = [float(x.strip()) for x in args.stats.split(",")]
    if len(stats) != 6:
        raise SystemExit("--stats 要六个数：base_frag,base_prog,base_over,max_frag,max_prog,max_over")
    stats = [int(v) if v.is_integer() else v for v in stats]

    entry = {
        "id": cid,
        "name": args.name,
        "display_names": args.display,
        "display_name_en": args.display_en,
        "art": {},
        "art_style": args.style,
        "stats": {"base": stats[:3], "max": stats[3:]},
        "char_type": args.char_type,
        "base_character": True,
        "skill": {
            "id": args.skill_id,
            "unlock_level": args.skill_unlock_level,
            "description": args.skill_desc or "（没给描述）",
        },
        "version_from": "0.0.0",
    }
    if args.notes:
        entry["notes"] = args.notes
    if args.ability:
        # 去重 + 按 `gen.ABILITY_FLAGS` 的声明顺序落盘 ⇒ 同一份档案跑两次，manifest 的字一样。
        # 这一格不是官方名册的键（27 键之外）⇒ 不进记录，由生成器另起一张
        # `kEmbeddedAbilities`；口径见 tools/gen_custom_partners.py 的 5d 与 emit_abilities。
        entry["abilities"] = [a for a in gen.ABILITY_FLAGS if a in set(args.ability)]
    if args.require_language:
        # 不是官方那 27 键之一 ⇒ 不进名册记录，只进生成器另起的一张 kEmbeddedLanguageLocks
        # （build_record 是白名单，这个键漏不进引擎形状里；口径见 tools/gen_custom_partners.py 5c）
        entry["require_language"] = args.require_language
    if args.skill_id and args.skill_id not in official_skill_names(official):
        print(f"  WARN  技能名 {args.skill_id!r} 不在官方 99 条用过的技能名里 ⇒ "
              f"引擎按名字查工厂，查不到就是没有效果；先核对 evidence/round23/技能分派表.md")
    if not args.skill_id and args.skill_desc:
        print(f"  技能只记了描述、id 留空 ⇒ 引擎那边这条能力不存在（官方 11 条也是这个形状）。"
              f"要它真的生效得看有没有别的路：")
        if any(word in args.skill_desc.lower() for word in AUTOPLAY_WORDS):
            if "autoplay" in (args.ability or []):
                print(f"     『自动播放』是我们实现的，不是引擎的：这一号已经在 manifest 里标了 "
                      f"`abilities: [\"autoplay\"]` ⇒ 选中它时角色门会打开自动播放（#136），"
                      f"**不用改源码、也不用改机上配置**。")
            else:
                print(f"     『自动播放』是我们实现的，不是引擎的：请给这一号标上 "
                      f"`--ability autoplay`（选中时角色门才会打开自动播放）；"
                      f"光写进描述、或只改配置里那颗 `partners.gate.target_id` 都不算数"
                      f"—— 后者只在名册一条没标的时候才起作用。")
        if "custom_gauge" in (args.ability or []):
            print(f"     血条融合（风暴流血 + 宿命光下限）同样标在 `abilities` 里"
                  f"（custom_gauge）⇒ 选中这一号时自制血条接管，换成别的角色交回引擎。")

    print(f"目标：id {cid} ｜ name {args.name} ｜ 技能 {args.skill_id or '(无)'}")
    outdir = REPO / f"evidence/round{args.round}/char{cid}"
    art = make_art(args, cid, outdir)
    entry["art"] = {kind: str(path.relative_to(REPO)) for kind, path in art.items()}

    backup = MANIFEST.read_text(encoding="utf-8")
    manifest["characters"].append(entry)
    MANIFEST.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
                        encoding="utf-8", newline="\n")
    result = gen.main([])
    if result != 0:
        MANIFEST.write_text(backup, encoding="utf-8", newline="\n")
        print("生成器判定不合格 ⇒ manifest 已回滚，素材留在证据目录里")
        return result

    # 这份"日志里必须有哪几行"单独抽成函数：它是**装机验收单的出处**，
    # 抽出来才好在 character_profile_selftest 里逐字钉（日志串 = 契约）。
    print_next_steps(args, cid, manifest)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
