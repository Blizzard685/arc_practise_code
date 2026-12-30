// 生成文件，别手改 —— 生成器 tools/gen_custom_partners.py（来源 configs/custom_partners.json）
// 每个键为什么是这个值：见 configs/custom_partners.json 里逐角色的 skill.description
// 与 evidence/round25/闸门补丁.md；检查由生成器做（id 定义域、跳板格、画布尺寸、等长交付）。
#pragma once

struct EmbeddedArt {
    int character_id;
    // 槽位：0=立绘卡 char/NN_mp.png、1=头像 char/NN_icon.png、2=详情立绘 char/1080/NN.png。
    // 取值必须与 CustomPartners.cpp 的 PartnerArtSlot 一致（这份生成物在命名空间之外，引用不到那个 enum）。
    int slot;
    const unsigned char *data;
    std::size_t size;
};

inline constexpr std::string_view kExtraPartnerRecords = R"json([
{
  "character_id": 98,
  "base_character": true,
  "name": "deepseek_flash",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 55,
  "base_prog": 35,
  "base_over": 35,
  "max_frag": 78,
  "max_prog": 61,
  "max_over": 61,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["大肥鱼", "ディープシーク フラッシュ", "딥시크 플래시"]
},
{
  "character_id": 100,
  "base_character": true,
  "name": "seed",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 60,
  "base_prog": 47.5,
  "base_over": 25,
  "max_frag": 90,
  "max_prog": 70,
  "max_over": 47.5,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "frags_kou",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["豆包"]
},
{
  "character_id": 101,
  "base_character": true,
  "name": "gpt",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 55,
  "base_prog": 35,
  "base_over": 35,
  "max_frag": 78,
  "max_prog": 61,
  "max_over": 61,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "gauge_hard",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["GPT"]
},
{
  "character_id": 102,
  "base_character": true,
  "name": "deepseek_pro",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 55,
  "base_prog": 35,
  "base_over": 35,
  "max_frag": 78,
  "max_prog": 61,
  "max_over": 61,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["大！肥鱼"]
},
{
  "character_id": 103,
  "base_character": true,
  "name": "glm",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 55,
  "base_prog": 35,
  "base_over": 35,
  "max_frag": 78,
  "max_prog": 61,
  "max_over": 61,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["智谱"]
},
{
  "character_id": 104,
  "base_character": true,
  "name": "claude",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 55,
  "base_prog": 35,
  "base_over": 35,
  "max_frag": 78,
  "max_prog": 61,
  "max_over": 61,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "gauge_tempest",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["克劳德小姐"]
},
{
  "character_id": 105,
  "base_character": true,
  "name": "gemini",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 54,
  "base_prog": 71,
  "base_over": 51.5,
  "max_frag": 125,
  "max_prog": 160,
  "max_over": 120,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "skill_saya_konzetsu",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["极其极其极其猫"]
},
{
  "character_id": 106,
  "base_character": true,
  "name": "grok",
  "is_available": false,
  "is_previewable": false,
  "base_frag": 55,
  "base_prog": 35,
  "base_over": 35,
  "max_frag": 78,
  "max_prog": 61,
  "max_over": 61,
  "char_type": 0,
  "skill_unlock_level": 0,
  "skill_id": "frags_kou",
  "uncap_cores": [],
  "uncap_version_from": "0.0.0",
  "version_from": "0.0.0",
  "search_strings": ["Grok"]
}
])json";

inline constexpr std::array<EmbeddedArt, 24> kEmbeddedArt = {
    EmbeddedArt{98, 0, kChar98Mp, sizeof(kChar98Mp)},
    EmbeddedArt{98, 1, kChar98Icon, sizeof(kChar98Icon)},
    EmbeddedArt{98, 2, kChar98Big, sizeof(kChar98Big)},
    EmbeddedArt{100, 0, kChar100Mp, sizeof(kChar100Mp)},
    EmbeddedArt{100, 1, kChar100Icon, sizeof(kChar100Icon)},
    EmbeddedArt{100, 2, kChar100Big, sizeof(kChar100Big)},
    EmbeddedArt{101, 0, kChar101Mp, sizeof(kChar101Mp)},
    EmbeddedArt{101, 1, kChar101Icon, sizeof(kChar101Icon)},
    EmbeddedArt{101, 2, kChar101Big, sizeof(kChar101Big)},
    EmbeddedArt{102, 0, kChar102Mp, sizeof(kChar102Mp)},
    EmbeddedArt{102, 1, kChar102Icon, sizeof(kChar102Icon)},
    EmbeddedArt{102, 2, kChar102Big, sizeof(kChar102Big)},
    EmbeddedArt{103, 0, kChar103Mp, sizeof(kChar103Mp)},
    EmbeddedArt{103, 1, kChar103Icon, sizeof(kChar103Icon)},
    EmbeddedArt{103, 2, kChar103Big, sizeof(kChar103Big)},
    EmbeddedArt{104, 0, kChar104Mp, sizeof(kChar104Mp)},
    EmbeddedArt{104, 1, kChar104Icon, sizeof(kChar104Icon)},
    EmbeddedArt{104, 2, kChar104Big, sizeof(kChar104Big)},
    EmbeddedArt{105, 0, kChar105Mp, sizeof(kChar105Mp)},
    EmbeddedArt{105, 1, kChar105Icon, sizeof(kChar105Icon)},
    EmbeddedArt{105, 2, kChar105Big, sizeof(kChar105Big)},
    EmbeddedArt{106, 0, kChar106Mp, sizeof(kChar106Mp)},
    EmbeddedArt{106, 1, kChar106Icon, sizeof(kChar106Icon)},
    EmbeddedArt{106, 2, kChar106Big, sizeof(kChar106Big)},
};

struct DisplayNameEn {
    int character_id;
    const char *text;
};

inline constexpr std::array<DisplayNameEn, 8> kEmbeddedDisplayNamesEn = {
    DisplayNameEn{98, "DeepSeek flash"},
    DisplayNameEn{100, "Seed"},
    DisplayNameEn{101, "GPT"},
    DisplayNameEn{102, "DeepSeekPro"},
    DisplayNameEn{103, "GLM"},
    DisplayNameEn{104, "Claude"},
    DisplayNameEn{105, "Gemini"},
    DisplayNameEn{106, "Grok"},
};

struct LanguageLock {
    int character_id;
    // 只有引擎此刻的语言 == 这一串时，才把这颗 id 注进解锁名单；对不上 ⇒ 不注，
    // 并把引擎名单里已有的那颗摘掉 ⇒ 角色带锁、点不动（锁的画法是引擎的）。
    const char *require_language;
};

inline constexpr std::array<LanguageLock, 1> kEmbeddedLanguageLocks = {
    LanguageLock{104, "en"},
};

struct EmbeddedAbility {
    int character_id;
    // 位：1=自动播放（kAbilityAutoplay）、2=自制血条·融合（kAbilityCustomGauge）、
    // 4=自制血条·困难（kAbilityCustomGaugeHard）。
    // 取值必须与 config/PartnerConfig.h 那三个常量逐位对上（这份生成物在命名空间之外，
    // 引用不到它们）；对不上的位由 CustomPartners.cpp 的 AbilityFlags warn 出来并按
    // 『没有这个能力』处理。
    unsigned int flags;
};

inline constexpr std::array<EmbeddedAbility, 4> kEmbeddedAbilities = {
    EmbeddedAbility{98, 1},  // autoplay
    EmbeddedAbility{101, 4},  // custom_gauge_hard
    EmbeddedAbility{102, 1},  // autoplay
    EmbeddedAbility{104, 2},  // custom_gauge
};

struct EmbeddedSkillText {
    int character_id;
    // 选人页「技能描述」那一格要显示的整句。`text_zh` 一定有；`text_en` 空 ⇒
    // 引擎此刻是英文时也交这句（宁可看到中文，也不要看到「-」）。
    const char *text_zh;
    const char *text_en;
};

inline constexpr std::array<EmbeddedSkillText, 8> kEmbeddedSkillTexts = {
    EmbeddedSkillText{98, "自动播放 - 游玩时由搭档代为击打音符", "AUTO PLAY - Notes are hit automatically while playing"},
    EmbeddedSkillText{100, "残片 - 以歌曲结算成绩为基准值获得残片奖励", "FRAGMENTS - Gain bonus fragments based on song score"},
    EmbeddedSkillText{101, "困难 - 回忆率归零后直接判定为乐曲失败，且模糊（FAR）判定不获得回忆率", "HARD - Track Lost when Recollection Rate reaches 0%, no Recollection Rate gain on FAR"},
    EmbeddedSkillText{102, "自动播放 - 游玩时由搭档代为击打音符", "AUTO PLAY - Notes are hit automatically while playing"},
    EmbeddedSkillText{103, "滚木", "ROLLING LOG"},
    EmbeddedSkillText{104, "困难 - 风暴收集条，回忆率下限随游玩逐渐抬高", "HARD - Tempest Gauge, the minimum Recollection Rate rises as the song goes on"},
    EmbeddedSkillText{105, "困难 - 哑忍命运", "HARD - Endure Fate"},
    EmbeddedSkillText{106, "残片奖励", "FRAGMENT BONUS"},
};
